# TC22 v2.00 — Thermal System Modeling & Control Theory

This document explains the lumped thermal plant model, 2-state Luenberger Disturbance Observer + Feedforward (DOB+FF) controller, 60 ms model-based coast-ahead braking, Load-Proportional $T_2$ Boost, 4-phase docked characterization wizard, and 3-stage TCR-normalized Tip Auto-ID implemented in [`src/tip_ctrl.c`](../src/tip_ctrl.c), [`src/tip_ctrl.h`](../src/tip_ctrl.h), and [`tools/bench/sim_dob.py`](../tools/bench/sim_dob.py).

For the underlying stock v1.28 TIM1 ISR timing, ADC1/2/3 sampling, and Simulink-style PID path, see [V133_CONTROL_LOOP_REFERENCE.md](V133_CONTROL_LOOP_REFERENCE.md). For physical hardware measurements, see [V133_BENCH_CHARACTERIZATION.md](V133_BENCH_CHARACTERIZATION.md).

---

## 1. Why Replace Stock PID?

The stock Geeboon TC22 v1.28 firmware runs a single fixed-gain Simulink-style PID (`P=18, I=1, D=5`) at **50 Hz** ($\Delta t = 20\text{ ms}$) inside the `TIM1` capture/compare ISR. That architecture has three fundamental limitations on a high-power (160–240 W) C245 cartridge:

1. **One gain set cannot fit all tip geometries:** A fine conical tip ($C_{\text{th}} \approx 2.2\text{ J/K}$) and a heavy knife or heat-set insert tip ($C_{\text{th}} \approx 2.6\text{–}3.5\text{ J/K}$) have different thermal masses and ambient losses. Fixed gains cause `+8 °C` to `+10 °C` cold heat-up overshoot and `14–16 s` settling times.
2. **Actuation + thermal transport lag ($\approx 60\text{ ms}$):** Because the thermocouple is sampled near the end of each 20 ms PWM period (`CC3` at 90% duty) and the new duty applies on the next cycle, plus heat must diffuse from the heater winding to the series thermocouple, a reactive PID keeps pushing power right past the setpoint.
3. **Integral windup on joint contact & lift-off:** When a tip touches a heavy ground plane (drawing `30–60 W`), a conventional integrator winds up slowly and then overshoots when the iron lifts off the joint.

In **v2.00**, any unrecognized tip automatically falls back to the unmodified stock v1.28 PID. Once a saved tip profile is positively identified (or manually selected), the firmware switches to a **per-tip 2-state Luenberger Disturbance Observer + Feedforward (DOB+FF)** controller with **60 ms model-based coast-ahead braking** and optional **Load-Proportional $T_2$ Boost**.

---

## 2. Lumped Thermal Plant Model

Each cartridge is modeled as a lumped thermal capacitance $C_{\text{th}}$ (in $\text{J/K}$) representing the heated core/tip body at measured core temperature $T_1(t)$, losing heat to ambient $T_{\text{amb}}$ through an effective thermal resistance $R_{\text{th}}$ (in $\text{K/W}$), and subjected to an unknown external soldering load $q(t)$ (in $\text{W}$, positive when heat flows *out* of the tip into a joint). Heat conducted from the heater core ($T_1$) down the narrow tip neck ($R_{\text{tip}}$) to the soldering face ($T_2$) creates a load-dependent temperature drop $T_1 - T_2 \approx q(t)\,R_{\text{tip}}$:

$$C_{\text{th}}\,\frac{dT_1}{dt} = P(t - L) - \frac{T_1(t) - T_{\text{amb}}}{R_{\text{th}}} - q(t)$$

![Physical C245 cartridge thermal path and equivalent RC network](images/tip_thermal_model.png)

### Physical Parameters Stored Per Tip (`tip_profile_t`)

Defined in [`src/tip_ctrl.h`](../src/tip_ctrl.h):

| Parameter | Field | Units | Typical C245 Range | Physical Meaning |
|---|---|---|---|---|
| $C_{\text{th}}$ | `c_th` | $\text{J/K}$ | `2.1 – 2.8` | Thermal capacitance (energy needed to raise tip by `1 °C`) |
| $R_{\text{th}}$ | `r_th` | $\text{K/W}$ | `31 – 42` | Steady-state thermal resistance to air at `310 °C` |
| $P_{\max}$ | `p_max_w` | $\text{W}$ | `155 – 175` | Effective full-duty heater power under PSU sag |
| $K_p$ | `kp` | $\text{permille/°C}$ | `34 – 44` | Auto-derived proportional gain scaled to $C_{\text{th}}/P_{\max}$ |
| $\tau_{\text{cool}}$ | `tau_cool_s` | $\text{s}$ | `85 – 130` | Passive cooling time constant (used for warm Auto-ID) |
| $R_{BA}, R_{CA}$ | `r_ba`, `r_ca` | dimensionless | `0.64 – 1.58` | Post-pulse thermal diffusion ratios (used for cold Auto-ID) |
| $R_{25^\circ\text{C}}$ | `tip_mohm` | $\text{m}\Omega$ | `2400 – 2950` | Heater resistance normalized to `25 °C` |
| $R_{\text{tip}}$ | `r_tip_cpw` | $\text{°C/W}$ | `0` (global) or custom | Core-to-tipface gradient for Load-Proportional $T_2$ Boost |

---

## 3. 2-State Luenberger Disturbance Observer + Feedforward (`dob_compute_step`)

The controller runs every $\Delta t = 0.02\text{ s}$ (`50 Hz`) in `dob_compute_step()` ([`src/tip_ctrl.c`](../src/tip_ctrl.c)).

```mermaid
flowchart TD
    Tmeas["Measured T_meas (raw_c)"] --> Innov(("e_obs = T_meas - T_hat"))
    That["State T_hat"] -->|"-"| Innov

    Innov -->|"g1 * e_obs"| ThatDot["dT_hat/dt = (P_prev - P_loss - q_hat)/C_th + g1*e_obs"]
    Innov -->|"-g2 * e_obs"| QhatDot["dq_hat/dt = -g2 * e_obs"]

    ThatDot --> IntT["Euler Step -> T_hat"]
    QhatDot --> IntQ["Euler Step + Anti-Windup -> q_hat [W]"]

    IntT --> That
    IntQ --> Qhat["Estimated Load q_hat [W]"]

    Qhat --> Boost["Optional T2 Boost (g_dtc_offset)"]
    Set["Setpoint T_set"] --> EffSet(("T_eff = T_set + Boost"))
    Boost --> EffSet

    IntT --> Pred["60 ms Coast-Ahead: T_pred = T_hat + 0.06 * dT_model/dt"]
    EffSet --> Err(("err = T_eff - T_pred"))
    Pred -->|"-"| Err

    EffSet --> FF["Feedforward: u_ff = ((T_eff - T_amb)/R_th + q_hat) / P_max * 1000"]
    Qhat --> FF

    FF --> SumU(("u = clamp(u_ff + Kp * err, 0..1000)"))
    Err -->|"Kp * err"| SumU
    SumU --> PWM["TIM1 CCR4 Duty & P_prev for next tick"]
```

### Step 1 — Augmented State-Space Observer

We augment the 1-node plant with a second state representing the unknown external heat load $q(t)$ (modeled as piecewise constant, $\dot{q} = 0$):

$$\begin{bmatrix} \dot{\hat{T}} \\ \dot{\hat{q}} \end{bmatrix} = \begin{bmatrix} -\frac{1}{R_{\text{th}} C_{\text{th}}} & -\frac{1}{C_{\text{th}}} \\ 0 & 0 \end{bmatrix} \begin{bmatrix} \hat{T} \\ \hat{q} \end{bmatrix} + \begin{bmatrix} \frac{1}{C_{\text{th}}} \\ 0 \end{bmatrix} \left(P_{\text{prev}} + \frac{T_{\text{amb}}}{R_{\text{th}}}\right) + \begin{bmatrix} g_1 \\ -g_2 \end{bmatrix} \bigl(T_{\text{meas}} - \hat{T}\bigr)$$

Notice the sign on $-g_2$: if a cold joint pulls $T_{\text{meas}} < \hat{T}$, the innovation $e_{\text{obs}} = T_{\text{meas}} - \hat{T}$ is **negative**, so $\dot{\hat{q}} = -g_2 e_{\text{obs}}$ is **positive** — immediately increasing the estimated load $\hat{q}$ in Watts.

#### Pole Placement for Observer Gains $(g_1, g_2)$

The observer error dynamics $\tilde{T} = T_1 - \hat{T}$ have the characteristic polynomial:

$$s^2 + \left(g_1 + \frac{1}{R_{\text{th}} C_{\text{th}}}\right) s + \frac{g_2}{C_{\text{th}}} = 0$$

Since $1/(R_{\text{th}} C_{\text{th}}) \approx 0.01\text{ s}^{-1} \ll g_1$, matching a standard critically-damped second-order prototype $s^2 + 2\zeta\omega_n s + \omega_n^2 = 0$ yields:

$$g_1 = 2\zeta\omega_n, \qquad g_2 = C_{\text{th}}\,\omega_n^2$$

In firmware (`src/tip_ctrl.c`), the observer uses:
- **Natural frequency:** $\omega_n = 8.0\text{ rad/s}$ ($\tau_{\text{obs}} \approx 125\text{ ms}$)
- **Damping ratio:** $\zeta = 0.85$
- **Clamping:** $\hat{q} \in [-30\text{ W},\; 0.95\,P_{\max}]$

This gives a clean noise floor (`< 1 W` RMS in still air) while tracking a `45 W` ground-plane contact within ~`200 ms`.

### Step 2 — 60 ms Model-Based Coast-Ahead Braking

Instead of differentiating noisy thermocouple samples (which amplifies 50 Hz / 10 Hz ADC noise in a standard D-term), the controller predicts the temperature **60 ms ahead** using the *noise-free model velocity*:

$$\dot{T}_{\text{model}} = \frac{P_{\text{prev}} - (\hat{T} - T_{\text{amb}})/R_{\text{th}} - \hat{q}}{C_{\text{th}}}$$

$$T_{\text{pred}} = \hat{T} + 0.06\,\dot{T}_{\text{model}}, \qquad e_{\text{pred}} = T_{\text{eff}} - T_{\text{pred}}$$

Because `0.06 s` matches the measured ~60 ms actuation/diffusion dead time $L$, the heater begins backing off at the right moment to approach `310 °C` cleanly instead of coasting past it.

### Step 3 — Feedforward + Proportional Control Law

$$P_{\text{ff}} = \frac{T_{\text{eff}} - T_{\text{amb}}}{R_{\text{th}}} + \hat{q}$$

$$u = \text{clamp}\!\left(\frac{P_{\text{ff}}}{P_{\max}} \cdot 1000 + K_p\,e_{\text{pred}},\;\; 0,\;\; 1000\right)$$

Because the proportional gain $K_p$ is auto-derived during characterization as:

$$K_p = \text{clamp}\!\left(\frac{2.6\,C_{\text{th}}}{P_{\max}} \cdot 1000,\;\; 15,\;\; 90\right)$$

the closed-loop proportional bandwidth $\omega_c \approx \frac{K_p}{1000} \cdot \frac{P_{\max}}{C_{\text{th}}} \approx 2.6\text{ rad/s}$ is **normalized across all tip masses and heater resistances**.

### Step 4 — Directional Anti-Windup

If the PWM output saturates at `1000` (100%) or `0` (0%), $\hat{q}$ is frozen **only if it would wind further away from zero**:
- At `duty == 1000`: block $\dot{\hat{q}} > 0$ when $\hat{q} > 0$, but **always allow** $\dot{\hat{q}} < 0$ so $\hat{q}$ unwinds immediately on lift-off.
- At `duty == 0`: block $\dot{\hat{q}} < 0$ when $\hat{q} < 0$, but allow unwinding back toward `0`.

---

## 4. Load-Proportional $T_2$ Boost & Ambient-Scaled Calibration Offset

### Load-Proportional $T_2$ Boost (`g_dtc_offset`)

In a C245 cartridge, the thermocouple sits inside the heater core ($T_1$), while solder melts at the outer tip face ($T_2$). Under steady soldering load $q$, there is an internal gradient:

$$T_1 - T_2 \approx q \cdot R_{\text{tip}}$$

When `boost_en == 1` on a tip profile (and the iron is in active Run mode, $T_{\text{set}} < 380^\circ\text{C}$, and $|T_{\text{meas}} - T_{\text{set}}| < 40^\circ\text{C}$), the controller uses the observer's live Wattage estimate $\hat{q}$ to raise the effective core setpoint:

$$B_{\text{target}} = \begin{cases} \text{clamp}\!\bigl((\hat{q} - q_{\text{trig}}) \cdot R_{\text{tip}},\; B_{\min},\; B_{\max}\bigr) & \text{if } \hat{q} > q_{\text{trig}} \\ 0 & \text{otherwise} \end{cases}$$

It passes through an asymmetric first-order filter:
- **Fast attack ($\tau = 0.25\text{ s}$)** on joint contact
- **Immediate release ($\tau = 0.20\text{ s}$)** on lift-off (zero post-joint latch)

### Ambient-Scaled Per-Tip `Temp Offset`

Instead of subtracting a fixed static offset at all temperatures (which makes a room-temperature tip with `-18 °C` offset read falsely warm or cold), v2.00 scales `temp_offset_c` linearly from `0%` at $T_{\text{amb}}$ to `100%` at `310 °C`:

$$\text{offset}_{\text{eff}}(T) = \text{temp\_offset\_c} \cdot \text{clamp}\!\left(\frac{T_{\text{uncorr}} - T_{\text{amb}}}{310 - T_{\text{amb}}},\;\; 0,\;\; 1.5\right)$$

---

## 5. Benchmark Validation (Hardware & Simulation)

### Real Hardware Cold Heat-Up (`50 → 310 °C`, C245 Knife Tip)

Measured directly on physical TC22 hardware over USB CDC telemetry: DOB+FF reaches `305 °C` faster (`4.42 s` vs. `5.70 s` stock) while cutting cold overshoot roughly in half (`+4.9 °C` vs. `+9.6 °C` stock):

![Real hardware cold heat-up comparison: Stock PID vs DOB+FF](images/bench_cold_heatup_stock_vs_dob.png)

### Simulated 45 W Ground-Plane Transient Load & Lift-Off (`tools/bench/sim_dob.py`)

Under a sudden `45 W` step load for `4 s` followed by instant lift-off, DOB+FF limits droop (`-3.4 °C` vs. `-4.9 °C`) and recovers back to `310 °C` during the joint without post-lift-off overshoot compared to a tuned `Fast PID (50/8/8)`:

![Simulated 45 W ground-plane contact and lift-off: Fast PID vs DOB+FF](images/sim_dob_validation.png)

---

## 6. 4-Phase Docked Characterization Wizard (`wizard_control_step`)

To populate a tip's physical model automatically without external test gear, `wizard_control_step()` ([`src/tip_ctrl.c`](../src/tip_ctrl.c)) runs a ~30-second docked sequence while continuously monitoring PB7 (stand dock), tip faults, and a 3-cycle `335 °C` overheat cutoff:

```mermaid
flowchart LR
    P1["1. Thermal Ping (2.0 s)
    100 ms @ 90%, <= 65 °C cap
    Extracts: R_ba, R_ca, R_25C"] --> P2["2. Cold Heat-Up (<= 15 s)
    100% duty to 270 °C, brake to 310 °C
    Extracts: P_max, C_th, Kp"]
    P2 --> P3["3. Thermal Soak (18 s)
    Hold 310 °C, avg final 5 s power
    Extracts: P_idle, R_th"]
    P3 --> P4["4. Passive Cool (6 s)
    Heater OFF, sample t=0.5 s to 6.0 s
    Extracts: tau_cool_s"]
```

### Parameter Extraction Equations

1. **Thermal Ping (`PING`, 2.0 s):**
   - `200 ms` pre-baseline $T_0$, `100 ms` pulse at `90%` duty (capped at `65 °C`), `1700 ms` passive decay.
   - Measures mean $\Delta T$ in three post-pulse windows: **A** (`100–250 ms`), **B** (`600–900 ms`), **C** (`1200–1600 ms`).
   - Computes geometry-specific diffusion ratios:
     $$R_{BA} = \frac{\overline{\Delta T}_B}{\overline{\Delta T}_A}, \qquad R_{CA} = \frac{\overline{\Delta T}_C}{\overline{\Delta T}_A}$$
   - Averages cartridge resistance during the pulse and normalizes to `25 °C`.
2. **Cold Heat-Up (`HEATUP`, `80 → 220 °C` linear ramp window):**
   - Measures mean full-power input $\overline{P}_{\max}$ and ramp slope $S = \frac{T_{\text{hi}} - T_{\text{lo}}}{\Delta t_{\text{ramp}}}$.
   - Computes:
     $$C_{\text{th}} = \text{clamp}\!\left(\frac{\overline{P}_{\max}}{S},\; 0.8,\; 8.0\right), \qquad K_p = \text{clamp}\!\left(\frac{2.6\,C_{\text{th}}}{\overline{P}_{\max}} \cdot 1000,\; 15,\; 90\right)$$
3. **Thermal Soak (`SOAK`, 18 s at `310 °C`):**
   - Holds `310 °C` using DOB+FF and averages power over the final `5 s` (`P_idle`).
   - Computes:
     $$R_{\text{th}} = \text{clamp}\!\left(\frac{310 - T_{\text{amb}}}{P_{\text{idle}}},\; 12,\; 120\right)$$
4. **Passive Cool (`COOL`, 6 s heater OFF):**
   - Samples $T(0.5\text{ s})$ and $T(6.0\text{ s})$ ($\Delta t = 5.5\text{ s}$) and solves Newton's law of cooling using a pure-C `fast_logf()`:
     $$\tau_{\text{cool}} = \frac{5.5}{\ln\!\left(\frac{T(0.5) - T_{\text{amb}}}{T(6.0) - T_{\text{amb}}}\right)}$$

---

## 7. 3-Stage TCR-Normalized Tip Auto-ID

Whenever a tip is inserted (after a `0.5 s` stock detection settle window), `tip_ctrl_control_hook()` ([`src/tip_ctrl.c`](../src/tip_ctrl.c)) normalizes the measured cartridge resistance back to `25 °C` using the empirically measured C245 temperature coefficient (`+18 mΩ / 100 °C`):

$$R_{25^\circ\text{C}} = R_{\text{meas}} - \text{round}\!\left(\frac{\max(0,\,T - 25) \cdot 18}{100}\right)$$

It then cascades through three stages, falling back to **Stock PID** if no unique match is found:

```mermaid
flowchart TD
    Insert["Tip Inserted (0.5 s settle) + Normalize R to 25 °C"] --> S1{"Stage 1: Instant R_25C Match?
    err <= 45 mOhm & margin >= 110 mOhm"}
    S1 -->|Yes| Done["Active DOB+FF Profile
    (+ 80/20 cold EMA refine if <= 60 °C)"]
    S1 -->|No| TempCheck{"Tip Temp & State?"}

    TempCheck -->|"Warm (> 45 °C) & Heater OFF"| S2{"Stage 2: 3.0 s Passive Cool Watch
    Match tau_cool (< 12% err, 1.4x margin)
    among R-compatible tips (+/-120 mOhm)"}
    S2 -->|Yes| Done
    S2 -->|No| Fallback["Remain on Stock v1.28 PID"]

    TempCheck -->|"Cold (<= 45 °C), Docked,
    Sleep/Standby (not Scald Lock)"| S3{"Stage 3: Cold Thermal Ping (2.0 s)
    Euclidean dist(R_ba, R_ca) < 0.16
    among R-compatible tips (+/-120 mOhm)"}
    S3 -->|Yes| Done
    S3 -->|No| Fallback
```

- **Cold-Only EMA Refinement (`refine_tip_mohm`):** On high-confidence cold IDs ($\le 60^\circ\text{C}$), the stored `tip_mohm` is gently refined via an `80/20` EMA (`(4 * old + new) / 5`), only marking flash dirty if the stored resistance drifts by $\ge 8\text{ m}\Omega$.
- **Scald Lock Safety:** Auto-ID **never** fires a thermal ping or overrides `Tool_GetState() == 3` (Scalding Protection Lock).
