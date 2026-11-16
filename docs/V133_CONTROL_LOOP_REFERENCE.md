# TC22 v1.33 — current control-loop reference

Status: **requirements input for v1.33 PID autotune; not an autotune design.**
Based on the reconstructed source and the existing emulator/hardware tests. It
describes the control path as implemented, not a full physical system
identification.

## 1. Timing map

| Path | Rate / period | Context |
|---|---:|---|
| Heater PWM + PID + temperature sample (`TIM1_CC` / `CC3`) | `pid_freq_hz`, default **50 Hz** (20 ms) | TIM1 CC ISR, NVIC priority 0 |
| Current/voltage window processing (`CC4`) | same PWM period | TIM1 CC ISR |
| Off-time Vbus/current sample (`TIM1_UP`) | same PWM period | TIM1 update ISR |
| ADC3 current/voltage sampling | **10 kHz** | TIM3 TRGO/CC1 → ADC3 → DMA2 CH5 |
| ADC1/ADC2 thermocouple + NTC burst | once per PID step | software-started in CC3 |
| `Task_ControlLoop` | 2 ms | FreeRTOS priority 3; only flash save + tool state machine |
| `Task_UI` | 2 ms | priority 2 |
| `Task_InputAndFan` | 10 ms | priority 5 |
| `Task_Comm` | 1 ms | priority 6 |
| Encoder poll (TIM6) | 1 ms | TIM6 ISR |

The PID does **not** run in `Task_ControlLoop`. It runs in the TIM1
capture/compare interrupt, so it is timer-driven and preempts all tasks.
`pid_freq_hz` sets both the PID sample period and the heater PWM carrier;
`TIM0_SetFreq()` uses a 100 kHz timer base and `ARR = 100000/freq - 1`.
The default preset is 50 Hz. The code has special duty caps for 50 Hz and
373 Hz (90%); other frequencies use 98–99% sample points.

## 2. Heater modulation

- TIM1 is the heater timer, base clock 100 kHz after the /1200 prescaler.
- The PWM period is one PID period. CC4 sets the heater gate off at the
  requested duty; CC3 is the sample/control point near the end of the period
  (90% for 50/373 Hz, 98% otherwise). The update event re-enables the gate for
  the next cycle.
- `Heater_SetPWM(duty_permille)` applies the configured power limit, scales
  the duty to CCR4, and caps it. The PID output is 0..1000 permille.
- `Heater_CalcPowerAndLimit()` further limits duty from Vbus, current, tip
  factor and the configured max power; it can lower the power limit and clamp
  the output at 50..max.
- The heater-disabled build forces the gate off; the normal build is the
  physically active one.

## 3. Sensor acquisition

### ADC3 — current/voltage, 10 kHz
- TIM3 generates a 10 kHz trigger (120 MHz / 121 / 100).
- ADC3 scans channel 0 and channel 3 into DMA2 CH5: 500 interleaved
  current/voltage pairs (1000 halfwords), circular. The buffer is at
  `0x200005D0`.
- At the PWM duty edge (CC4), `ADC_ProcessDmaWindow()`:
  - finds the DMA write index and the window start;
  - computes pulse current, Vbus, estimated power, RMS power, effective power,
    instantaneous/median tip resistance;
  - updates a 10-entry history (10 PWM cycles = 200 ms at 50 Hz) and takes
    medians for Vbus/pulse current/effective power/resistance;
  - detects an open/missing tip (current below 1000 mA under sufficient duty).
- At the PWM update, `ADC_CalcAvgCurrent()` samples the off-time Vbus/current
  and maintains a 10-cycle average for Vbus-off.

### ADC1/ADC2 — thermocouple and NTCs, once per PID step
- Dual regular simultaneous mode, continuous, software-started; DMA1 CH1 moves
  60 halfwords. Channels cover thermocouple ch0/ch1, ambient NTC, MOSFET NTC,
  Vbus and Vref.
- `ADC_SampleAndFilterSensors()` stops the ADCs/DMA, sorts the burst groups
  (descending), applies a 5-cycle ring average to the auxiliary channels, does
  NTC lookup, scales Vbus, copies the thermocouple channels, then restarts the
  ADCs/DMA.
- The 5-cycle auxiliary average is **100 ms at 50 Hz**. The thermocouple path
  is selected by tip model (`Thermocouple_GetTargetTemp`: ch1 for models
  0/2/4, ch0 otherwise) and is not passed through the display moving average
  before the PID.

## 4. Temperature and PID sequence (CC3)

1. `Control_SyncPwmFreq()` checks the active preset's `pid_freq_hz`; if it
   changed, it reconfigures TIM1 (`TIM0_SetFreq`) and the PID `dt`.
2. `ADC_SampleAndFilterSensors()` performs the ADC1/ADC2 burst/filter above.
3. `Thermocouple_GetTargetTemp()` selects the TC channel.
4. `TC_Interp()` converts the raw TC ADC to °C with a 4-point piecewise-linear
   calibration (150/250/350/450 °C points; extrapolation outside).
5. `r128_temperature_combine()` caps the interpolated value, adds the ambient
   cold-junction temperature and subtracts the per-preset calibration offset.
   On a thermocouple error flag it returns ambient temperature instead.
6. The combined value is stored at `g_master+0x78` (`0x20000EC4`) and is the
   PID's feedback (`raw_temp`). It is not the display-filtered temperature.
7. `Thermocouple_And_PID_Step()` (`r128_control_step`) computes the target:
   - setpoint from the active preset/temporary override;
   - per-tip calibration/offset terms;
   - a target ramp (per-model step divided by the loop frequency, halved when
     the tip is within 10 °C of target);
   - then calls `PID_UpdateFromPreset(target, raw_temp)`.
8. `PID_UpdateFromPreset()` copies the active preset gains, `pid_band`,
   `pid_freq_hz` and `dt=1/freq`, then `PID_Compute()`.
9. The PID output (0..1000) is stored at `0x20000EB4`; `Heater_SetPWM()` applies
   it to TIM1 CCR4. `Graph_SampleAndFilter()` later updates the display graph.

The temperature/PID sample is taken near the end of the PWM period; the new
duty is applied for the next period. That introduces roughly one PWM period of
actuation delay on top of sensor/thermal lag.

## 5. PID structure and filters

The PID is a stock Simulink/Embedded-Coder-style implementation, not a plain
textbook parallel PID:

- P: `err = setpoint - feedback`, with an optional deadband; `p_term = err*kp`.
- I: trapezoidal integration of the P term, scaled by `dt/ki`, with saturation/
  anti-windup state (`sat_hi/lo_prev`, `clamped_prev`, `antiwindup_b0`).
- D: derivative on the P term with a first-order filter (`d_filt_tau`), `kd`;
  filtered state is kept in `prev_p_90`/`prev_err_8c`.
- There are bias/feed-forward and ramp terms (`bias_14`, `ramp_5c`), and an
  optional `band_mode` clamp. The band clamp is currently inert in stock/v1.31
  (the v1.31 menu help notes this); the autotune work should decide whether to
  enable it deliberately.
- Output is saturated to 0..1000 permille (`max_out`), then scaled/limited by
  heater power logic.
- Default preset gains: **P=18, I=1, D=5, band=40, freq=50 Hz**. These are
  firmware units, not necessarily standard PID units; do not assume
  Ziegler-Nichols gains map 1:1.

Display filtering is separate: `Graph_SampleAndFilter()` takes the raw
temperature, applies a median window of `freq/10` samples (5 at 50 Hz), then a
moving average (5 at 50 Hz), then `Temp_DisplaySnapFilter()` for the UI. That
filter is for the graph/display and must not be used as the autotune feedback
unless deliberately chosen.

## 6. What this means for PID autotune

- The controlled variable is the **unfiltered combined thermocouple
  temperature**; the ambient cold junction is itself a 5-cycle (100 ms)
  filtered NTC.
- The plant includes a **20 ms PWM/control period**, one-cycle actuation delay,
  heater/tip thermal lag, and sensor noise. At 50 Hz the loop is slow compared
  with the PWM but fast compared with the iron's thermal time constant.
- The PID's nonstandard I/D/anti-windup/ramp structure means tuning rules must
  be validated against this implementation, not just copied from a standard
  PID.
- Any autotune mode must coordinate with the TIM1 ISR (PID/ADC), the tool state
  machine (run/sleep/standby/off), power limiting, tip detection, and the
  thermocouple error flags.
- The v1.32 USB stream can log at 10–50 Hz, which is enough for relay/step
  response capture; a higher-rate scope is not needed for the thermal loop.

## 7. Open questions for the v1.33 specification

- Autotune at what setpoint/temperature range, and with which tip model?
- Relay feedback or step response for the first concept?
- On-device computation, or host-assisted fitting over USB?
- Apply gains automatically, show for confirmation, or only report Ku/Pu?
- Allowed overshoot, max temperature, timeout, abort conditions, and power limit
  during the test?
- Should the tuner run only in Run state with the tip inserted and the handle
  out of the stand?
- Is 50 Hz the required tuning frequency, or must 373 Hz also be characterized?
