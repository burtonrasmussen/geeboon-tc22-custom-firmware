# TC22 v1.33 — thermal response data capture

Status: **implemented as a development/bench feature**; the normal capture
image is heater-enabled and must be used with the tip fitted and the station
attended.

The goal is to record the real control response before changing the control
method: raw PID temperature, filtered display temperature, heater duty, power,
current, Vbus, setpoint and loop frequency over USB.

## Firmware features

### Temporary loop override

`USB_CMD_SET_LOOP` (`0x30`) payload:

```text
u8  cmd = 0x30
u16 loop_hz       (0 = restore; 50..373 allowed)
u16 duration_s    (1..300; 0 uses 300)
```

The command temporarily writes the active preset's `pid_freq_hz` and the
heater's active-frequency word, then lets `Control_SyncPwmFreq()` reprogram
TIM1 and the PID `dt` at the next control step. Nothing is saved to flash.
The override is restored:

- explicitly with `loop_hz = 0`;
- on USB disconnect;
- at the duration timeout.

The firmware also forces the stream rate to 0 when the override expires. The
stock sensor filters remain in place; their time constants scale with the loop
frequency (for example the auxiliary 5-cycle filter is 100 ms at 50 Hz and
13 ms at 373 Hz).

### Experiment sample

`USB_MSG_EXP_SAMPLE` (`0x8A`), 38 bytes:

| Offset | Field | Scale |
|---:|---|---|
| 0 | `ms` u32 | device ms |
| 4 | `set_c_x10` i16 | 0.1 °C |
| 6 | `raw_c_x10` i16 | **PID feedback** (combined TC, no display filter) |
| 8 | `display_c_x10` i16 | filtered UI/graph temperature |
| 10 | `ambient_c_x10` i16 | cold-junction NTC |
| 12 | `power_w_x10` u16 | filtered effective power |
| 14 | `duty_permille` u16 | commanded duty |
| 16 | `current_ma` u16 | pulse current |
| 18 | `vin_mv` u16 | Vbus-off estimate |
| 20 | `tip_mohm` u16 | tip resistance |
| 22 | `mos_c_x10` i16 | MOSFET NTC |
| 24 | `pid_freq_hz` u16 | actual active loop frequency |
| 26 | `state` u8 | Run/Sleep/Standby/Off |
| 27 | `error` u8 | error flags |
| 28 | `tool` u8 | tip/tool model |
| 29 | `flags` u8 | reserved |
| 30 | `pid_p_x1000` i16 | P gain ×1000 |
| 32 | `pid_i_x1000` i16 | I term ×1000 |
| 34 | `pid_d_x1000` i16 | D term ×1000 |
| 36 | `pid_band_x10` u16 | band ×10 |

`SET_STREAM` with mask bit 0 set selects these samples; mask 0 keeps the
original v1.32 36-byte snapshot.

### Markers

`USB_CMD_MARK` (`0x31`) carries a short ASCII label. The device returns
`USB_MSG_MARK` (`0x0A`) with `u32 device_ms + label`. The host also writes a
local event row, so markers are usable even if a frame is lost.

## Host capture

```bash
python3 tools/tc22_usb.py capture \
  --loop 373 --rate 373 --seconds 120 \
  --csv heat_run.csv
```

Keys while capturing:

- `p` — touching the 0.1" THT pin
- `g` — large ground plane
- `a` — back in air / insulated
- `m` — generic mark
- `q` — stop

Outputs:

- `heat_run.csv` — one row per experiment sample, including `host_time`, raw
  and display temperature, power, duty, current, Vbus, loop frequency and PID
  gains.
- `heat_run.csv.events.csv` — host time, last device ms and event label.

`--loop 50 --rate 50` gives the stock 20 ms control response. `--loop 373
--rate 373` gives ~2–3 ms samples (the stream scheduler can emit every 2 ms).
The device stream is capped at 373 Hz; the UI/display filter is not used for
the `raw_c_x10` column. The stock 20-float display window is clamped at 20
samples for loop rates above 200 Hz, so 373 Hz does not overflow the display
state (raw PID feedback was already correct).

## Suggested first experiment set

For each run, record the tip model, setpoint, power limit, supply voltage and
whether the handle was in the stand.

1. **Room-temperature heat-up**
   - Start capture with the station idle at room temperature.
   - Set the target from the UI (e.g. 250 °C).
   - Mark `m` at the moment heating starts.
   - Capture through the first approach to target and at least 10 s of steady
     state.
2. **Air steady state → 0.1" THT pin**
   - Hold steady in air; mark `a` for the air baseline.
   - Touch the pin; mark `p` immediately.
   - Hold 5–10 s; mark `a` on release.
3. **Large ground plane**
   - Repeat with `g`; hold long enough to see the dip and recovery.
4. **Return to insulated air**
   - After a loaded joint, withdraw to air; mark `a`.
   - Capture the overshoot/decay and the next steady state.

Keep the tip geometry and applied pressure consistent between runs. For
repeatability, use the same starting temperature and the same joint/plane.

## Limitations

- Temperature is sampled at the PID/control rate, not at 10 kHz. The current
  ADC3 path (10 kHz current/voltage) is not streamed raw; power is the filtered
  telemetry value and duty/current/Vbus allow host-side checks.
- The raw TC value includes the stock 4-point calibration and cold-junction
  addition; the cold junction itself is a 5-cycle average.
- At 373 Hz the stock filters are shorter in time than at 50 Hz. For a fair
  comparison, capture both rates and note it in the analysis.
- The first 50 ms after a loop-rate change may contain a transition; capture
  has a short settle before the experiment.
- The normal image is heater-enabled. The dry-run image disables the heater and
  is only for protocol testing.
