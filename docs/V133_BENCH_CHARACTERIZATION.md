# TC22 v1.33 — Docked Bench Harness & Thermal Characterization

Status: **bench-validated on real hardware** (GD32F303RET6 TC22 station, 23.8 V idle / 21.15 V loaded supply).

## 1. Automated Docked Bench Mode (`src/usb/usb_protocol.c`)

Added USB bench commands under `USB_MSG_CMD` (`0x06`) with ISR-locked `USB_MSG_MARK` timestamps and phase bits in `usb_exp_sample_t.flags` (wire size unchanged at 38 bytes; `.data = 0 B`):

| CMD | ID | Purpose | Hard Safety Limits |
|---|---:|---|---|
| `USB_CMD_PID_STEP` | `0x10` | Temporary RAM-only setpoint step (never marks flash dirty) | Cap `320 °C`, overheat abort `335 °C` (3-cycle debounce) |
| `USB_CMD_PID_RELAY` | `0x11` | TIM1-ISR Åström–Hägglund relay feedback with hysteresis | Cap `320 °C` (3-cycle debounce), 120 s timeout |
| `USB_CMD_TIP_PING` | `0x20` | Cold open-loop thermal impulse (`pre` → `heat` → `cool` → `hold_zero`) | Start `≤ 45 °C`, cap `65 °C` (3-cycle debounce) |
| `USB_CMD_BENCH_ABORT` | `0x32` | Immediate disarm, restore setpoint/loop/dock state | Always active; also triggers on USB disconnect |
| `USB_CMD_BENCH_DOCK` | `0x33` | Temporary stand-sensor override (`usb_bench_pre_state_machine`) | Bounded timeout (`≤ 300 s`), auto-clears on disconnect/fault |

Host runners: `tools/tc22_usb.py` (`ping`, `steps`, `relay`, `cooldown`, `dock`, `abort`) and `tools/analyze_bench.py`.

## 2. Bugs & Hardware Quirks Found

1. **`apply_loop()` corrupted `0x20001A74` (`g_tip_detect.id_class`):**
   * The earlier v1.33 `apply_loop()` wrote `hz` to `0x20001A74`, mistaking it for `pid_freq_hz`.
   * That address is actually `g_tip_detect.id_class` (`4000` for C210/C115, `50` for C245, `373` for C470). Overwriting it with `50` caused `Heater_SetPWM()` to set `CCR3 = 900` on top of `CCR4 = 900` (0 µs settling time), producing `581.5 °C` ADC rail glitches every 1.04 s and locking out `tip_gate128` into 16 W pulses.
   * **Fix:** Removed the `0x20001A74` write from `apply_loop()` / `restore_loop()` in `src/usb/usb_protocol.c`, and made `--loop 0` in `tools/tc22_usb.py` skip `USB_CMD_SET_LOOP`.
2. **Stock `tip_gate128.c` `uint8_t` overflow above 255 Hz:**
   * `r128_tip_sample_ready()` compares `uint8_t count` (`0x20000EA0`) against `uint16_t pid_freq_hz`. Above 255 Hz (e.g. 373 Hz), `count >= frequency` can never be true, so stock PID stays locked out.
3. **TC op-amp recovery time & max power ceiling:**
   * At 250 Hz (4 ms period, ~2.3 ms off-time), the TC amplifier does not recover from the 24 V heater pulse, tripping `E:01`. Stock 50 Hz (20 ms period) avoids this.
   * At 100% commanded duty on a `2.50 Ω` tip, the 24 V supply sags to `21.15 V` at `8.27 A` (`175 W` instantaneous → `166 W` effective at ~95–98% PWM). This is an Ohm's-law / PSU-sag ceiling, not software throttling.

## 3. Cold Thermal Ping Results (373 Hz, 100 ms & 250 ms @ 90% duty, `< 60 °C`)

Post-pulse diffusion ratios `R_ba = mean(ΔT[600..900ms]) / mean(ΔT[100..250ms])` and `R_ca = mean(ΔT[1200..1600ms]) / mean(ΔT[100..250ms])` cleanly separate all 4 tip families and are invariant to supply voltage, starting temperature, solder mass, and contact resistance:

| Tip | Pulse | `T₀` | Peak `ΔT` | `R_ba` | `R_ca` | Cold `mΩ` |
|---|---|---:|---:|---:|---:|---:|
| Heat-set (M4, run 1) | 100 / 250 ms | 29.3 / 35.1 °C | +12.3 / +29.4 °C | `0.771 / 0.783` | `0.643 / 0.662` | 2645 / 2653 |
| Heat-set (M4, repeat) | 100 ms | 35.1 °C | +12.7 °C | `0.786` | `0.659` | 2644 |
| Heat-set (M8) | 100 / 250 ms | 30.1 / 35.4 °C | +12.7 / +28.2 °C | `0.786 / 0.780` | `0.652 / 0.642` | 2676 / 2675 |
| Chisel (run 1 / repeat) | 100 ms | 29.5 / 31.9 °C | +10.2 / +9.3 °C | `0.947 / 0.949` | `0.832 / 0.823` | 2894 / 2867 |
| Small conical | 100 / 250 ms | 27.8 / 37.5 °C | +8.4 / +19.4 °C | `1.102 / 1.090` | `1.138 / 1.125` | 2405 / 2396 |
| Knife (tinned) | 100 / 250 ms | 28.6 / 34.8 °C | +7.4 / +16.8 °C | `1.315 / 1.235` | `1.445 / 1.322` | 2522 / 2529 |
| Knife (wiped clean) | 100 ms | 39.8 °C | +7.5 °C | `1.315` | `1.427` | 2530 |

## 4. Stock 50 Hz PID Characterization (`P=18, I=1, D=5`, `50 → 310 °C`)

* **Small conical 50 Hz relay (`250 °C ± 3 °C`, 50% duty):** `Pu = 5.895 s`, `Ku = 54.4 permille/°C`, dead time `L ≈ 60 ms`, passive cooldown `τ = 152–189 s` (`174 s` overall, `221 → 64 °C`), `C_th ≈ 2.25–2.38 J/K`, `R_th ≈ 73 K/W`.
* **All 4 tips stock heat-up (`50 → 310 °C`):**

| Tip | Ramp (`100–210 °C`) | `50 → 305 °C` | Peak Overshoot | Settle (`±2 °C`) | Soak (`4–12 s`) | Steady @ `310 °C` |
|---|---:|---:|---:|---:|---:|---:|
| Small Conical | `74.5 °C/s` | `5.30 s` | `+7.9 °C` (`317.9`) | `14.5 s` | `160 J` | `6.9 W` (`2.95%`) |
| Knife | `64.0 °C/s` | `5.70 s` | `+9.6 °C` (`319.6`) | `15.1 s` | `161 J` | `7.6 W` (`3.42%`) |
| Chisel | `70.2 °C/s` | `5.18 s` | `+8.5 °C` (`318.5`) | `13.6 s` | `180 J` | `8.2 W` (`4.57%`) |
| Heat-set (M4) | `81.0 °C/s` | `4.98 s` | `+8.1 °C` (`318.1`) | `13.7 s` | `280 J` | `7.4 W` (`3.36%`) |
