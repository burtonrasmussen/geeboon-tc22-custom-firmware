# Geeboon TC22 Custom Firmware — v2.00 Release Notes

Built from the reconstructed Geeboon TC22/TC24 v1.28 firmware codebase (`firmware/stock/TC24_TC22_1.28_20260509.bin` immutable reference). Preserves stock hardware safety gates, RTOS scheduling, flash settings compatibility, and Stock PID fallback while adding per-tip model-based control, 3-stage automatic tip identification, USB telemetry/configuration, and a desktop control app.

---

## Highlights

### 1. Per-Tip Luenberger DOB + Feedforward Controller
- **Stock PID by default:** Unrecognized tips automatically run the stock v1.28 PID controller; the custom controller activates only when a saved tip profile is positively identified (or manually selected).
- **2-State Luenberger Disturbance Observer + Feedforward (50 Hz):** Tracks estimated core temperature $\hat{T}$ and thermal load $\hat{q}$ using each tip's characterized $(C_{\text{th}}, R_{\text{th}}, P_{\max}, K_p)$, cutting heat-up overshoot from ~`+8 °C` to `~+1 °C` and settling time from `~16 s` to `~4 s`.
- **Per-Tip Load-Proportional $T_2$ Boost:** Optional per-tip dynamic boost (`Tip Boost`) adds load-proportional core compensation (`g_dtc_offset`) with fast attack (`0.25 s`) and instant lift-off release (`0.20 s`) — zero post-joint latch or overshoot.
- **Ambient-Scaled Per-Tip `Temp Offset`:** Linearly scales each tip's calibration offset from `0 °C` at ambient to 100% at `310 °C`, so cold tips read true room temperature while hot tips stay calibrated to a 191-212 thermocouple.
- **Per-Tip Quick Presets (1..3):** Each tip profile can store its own 3 Quick Preset temperatures (e.g., `200 / 220 / 240 °C` for a heat-set insert tip vs. `310 / 350 / 400 °C` for a chisel tip), automatically synced when that tip is active.

### 2. 3-Stage Automatic Tip Identification (TCR-Normalized)
- **Stage 1 — Instant Resistance ID (`< 0.3 s`, zero pulse):** Matches cartridge resistance normalized to `25 °C` (`+18 mΩ / 100 °C` C245 TCR compensation) when a tip is uniquely separated (`≤ 45 mΩ` match, `≥ 110 mΩ` margin to runner-up).
- **Stage 2 — Fast Warm Cooling Watcher (`3.0 s`, heater OFF):** For tips with close electrical resistance (e.g., Knife vs. HeatSet), measures passive cooling time constant $\tau_{\text{cool}}$ above `45 °C` among resistance-compatible candidates.
- **Stage 3 — Cold Thermal Ping (`1.8 s`, `≤ 45 °C`, docked only):** Fires a safe 100 ms pulse (`≤ 65 °C` cap) and matches diffusion ratios $(R_{BA}, R_{CA})$ among resistance-compatible candidates, returning immediately to Sleep.
- **Cold-Only EMA Learning:** Gently refines stored `tip_mohm` (80/20 EMA, flash write only on `≥ 8 mΩ` drift) on high-confidence cold IDs (`≤ 60 °C`).
- **Scald Lock Immunity:** Auto-ID never pings or overrides `state == 3` (Scald Lock).

### 3. On-Device Docked Tip Tuning Wizard & Wear-Leveled Flash Store
- **32 Dense Tip Slots:** Stored in a 4-page wear-leveled flash ring (`0x0807E000..0x0807FFFF`, monotonic sequence + CRC-32 + no-op diff guard) that **survives firmware reflashes** (`GEEBOON-MSD` only erases `0x0800C000..0x08066200`).
- **On-Device Wizard (`Tool Settings → Tip Profiles → Add / Tune Tip`):** Full-screen 24 px flicker-free UI running a 4-phase docked characterization (`Ping → 310 °C Heat-Up → 18 s Soak → 6 s Cool`) with continuous PB7 stand/overheat/fault watchdog.
- **Flicker-Free Main-Screen Tip Badge:** Shows active tip name (`Tip:Chisel`, `Tip:HeatSet`, or `Tip:Unknown`) on both Theme 0 and Theme 1 (Graph Mode).

### 4. USB CDC Protocol & `TC22 Studio` Desktop App
- **Full USB Read/Write Config API:** COBS-framed CRC-16 protocol over GD32F30x classic USBD CDC ACM (`TC22 v2.00 USB debug`), supporting live telemetry streaming, docked bench experiments, and full config read/write across Station Settings, Tool Presets, Tip Header, and Tip Profile slots.
- **`TC22 Studio` (`tools/tc22_studio.py`):** Tkinter + Matplotlib desktop app with 3 tabs:
  1. **Live Monitor** — real-time Temperature & Power strip chart + active tip/state readout.
  2. **Tip Profiles & Tuner** — edit tip names, offsets, per-tip Quick Presets, $R_{\text{tip}}$, Boost, JSON backup/restore, and one-click docked Tip Tuning with live & resulting Temperature/Power curves.
  3. **Station & Tool Settings** — edit all station and active tool settings with one-click flash save.
- **Dual-USB Calibration CLI (`tools/tc22_cal_probe.py`):** Simultaneous TC22 + ESP32-C3 (MAX31856 + Hakko 191-212) live offset calibration and tip profile backup/restore.

---

## Build Artifacts (`commit a3c7ec8`)

| Artifact | Size | SHA-256 |
|---|---:|---|
| `build/tc22_fw.bin` (normal) | `369,152` B | `2beb75245d79dda9769d4dfaba6f44fafdab637f943f7868bdc980ba9d1490bd` |
| `build/tc22_fw_dryrun.bin` (heater disabled) | `369,152` B | `92d435504bb9018445e1c030814bdf577f3b948dfb01998a32a44d523b4c3a3f` |

---

## Quickstart

### Flashing (Linux — `GEEBOON-MSD` Bootloader)
1. Power on the TC22 while holding the encoder button so it enumerates as `0484:5722` (`GEEBOON-MSD`, 512 KiB block device, e.g. `/dev/sdX`).
2. Verify the binary SHA-256 and flash with `mtools` (**never** `cp` or `dd oflag=sync`):
   ```bash
   sha256sum build/tc22_fw.bin
   sudo MTOOLS_SKIP_CHECK=1 mcopy -o -i /dev/sdX build/tc22_fw.bin ::/TC22.bin
   ```
3. Power-cycle the station. Saved tip profiles at `0x0807E000..0x0807FFFF` persist across flashes.

### Running `TC22 Studio`
```bash
python3 tools/tc22_studio.py
```

### Backing Up / Restoring Tip Profiles
```bash
python3 tools/tc22_cal_probe.py backup reference/user_tip_profiles.json
python3 tools/tc22_cal_probe.py restore reference/user_tip_profiles.json
```

---

## Verification Status & Known Limits
- **Automated Emulated Suite (`make verify`):** Covers build/layout audit, stock RTOS/clock/startup/scatter/preset/heater/temperature/control reconstruction parity, `image_diff`, `reset_images`, `data_relocations`, `differential`, `e2e_unicorn`, `v131_ui`, `v132_usb`, `usb_protocol`, `full_system`, and 45-case `screens_parity`.
- **Hardware Bench Verified:** Chisel, Knife, Conical, and HeatSet C245 cartridges characterized and verified on physical TC22 hardware (closed-loop DOB+FF step response, Load-Proportional $T_2$ Boost, 191-212 dual-USB calibration, empirical C245 $R(T)$ TCR measurement).
- **Known Limits:** Auto-ID and DOB+FF have been hardware-verified on C245 cartridges; T12/C210/C115 handles fall back to Stock PID unless explicitly characterized.
