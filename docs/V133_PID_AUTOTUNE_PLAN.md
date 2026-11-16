# TC22 v1.33 — PID autotune plan (requirements gathering)

Status: **pre-specification.** No autotune code is implemented yet. The current
control path is documented in
[V133_CONTROL_LOOP_REFERENCE.md](V133_CONTROL_LOOP_REFERENCE.md).

Base: v1.32 tag (`671ea0f`), normal image `2f2a0ddb...`, USB protocol and
telemetry available.

## Goal for v1.33

Test the concept of PID autotune on the real station, safely and reversibly.
The first version should characterize the thermal response and report candidate
gains; it should not silently overwrite validated presets.

## Step 0 — capture the current response

Before any autotune algorithm, use [V133_DATA_CAPTURE.md](V133_DATA_CAPTURE.md)
to record room-temperature heat-up, air steady state, 0.1" THT pin, large
ground plane and return-to-air responses. Capture both the stock 50 Hz loop and
the temporary 373 Hz loop override. Analyze:

- transport delay from duty/power step to raw temperature change;
- rise time, overshoot and settling at each transition;
- effect of the cold-junction/auxiliary filter and loop rate;
- whether the observed delay matches the 50–100 ms heat-flux estimate.

The data decides whether to keep PID, add feed-forward, raise the loop/ADC
rate, or change the sensor filtering.

## Candidate methods

| Method | What it measures | Pros | Cons |
|---|---|---|---|
| Relay feedback | Ultimate gain `Ku`, period `Pu` | Simple, robust, standard for thermal loops; small oscillation | Requires stable limit cycle; noise/hysteresis tuning |
| Step response | Plant gain, time constant, dead time (FOPDT) | Intuitive; one controlled step; easy to log | Needs steady baseline; fit sensitive to noise |
| PRBS / system ID | Full low-frequency model | Better model | More data, more host computation, harder to keep safe |

Recommended first concept: **relay feedback at a moderate setpoint**, with the
device logging temperature/duty/power over USB and the host (or a later
firmware step) computing `Ku`/`Pu`. This directly tests the concept with the
least new control code.

## Proposed concept (for discussion)

1. Host sends a reserved CMD (`0x10+`) to enter autotune.
2. Firmware requires: tip inserted, Run state, no error flags, valid ambient,
   heater enabled, and a safe setpoint (e.g. 250 °C, not 350 °C).
3. Relay: full duty when `T < setpoint - hysteresis`, zero when
   `T > setpoint + hysteresis`; hysteresis ~2–5 °C, max duty limited by the
   normal power limit.
4. Record timestamp, raw/combined temperature, setpoint, duty, power, Vbus and
   current at the 50 Hz control rate (USB `STREAM` at 50 Hz or a dedicated
   autotune log).
5. Stop after N stable cycles or a timeout (e.g. 120 s), or immediately on
   over-temperature, thermocouple error, tip removal, stand/sleep transition,
   or host abort.
6. Return `Ku`, `Pu`, cycle count, min/max/mean temperature, and a validity
   flag. Do **not** save gains unless a separate explicit `apply` command is
   sent.
7. Compute candidate PID gains from `Ku`/`Pu` using a conservative rule
   (Tyreus–Luyben or AMIGO), then validate them against the firmware's
   nonstandard PID structure. A first pass may report only `Ku`/`Pu`.

## Safety and state

- Autotune is a **bench mode**, not a normal user mode.
- Normal power limit and tip/temperature fault handling stay active.
- Hard max temperature and timeout; abort has priority over the relay.
- No heater output during host disconnect/watchdog timeout.
- Do not persist settings until validated; preserve the existing preset on
  abort.
- Keep the USB protocol transport unchanged; use a reserved CMD ID.

## Measurements and acceptance criteria

- Stable relay oscillation for at least 3–5 periods.
- `Pu` repeatability across two runs within a target tolerance (to be set).
- Candidate gains produce a response at least as good as the default preset
  for the chosen tip, without exceeding the allowed overshoot.
- All existing v1.31/v1.32 tests and the full gate still pass.

## Information needed from the user before implementation

1. Target setpoint and maximum allowed temperature for the first test.
2. Tip model(s) and power limit; station supply voltage.
3. Relay hysteresis or step amplitude preference.
4. On-device calculation vs host-assisted fitting for the first concept.
5. Whether candidate gains are reported only, shown for confirmation, or
   applied/saved automatically.
6. Acceptable overshoot, test duration, abort conditions.
7. Must 373 Hz be tuned too, or is 50 Hz sufficient for v1.33?
8. UI requirements: menu entry? host only? status screen?
