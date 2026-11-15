# Geeboon TC22 Soldering Station — Reverse Engineering & Custom Firmware

Research, binary patching, and incremental C reconstruction for the **Geeboon TC22** (Hardware `HardVER: 3.00`, `BootVER: 1.01`, base firmware `AppVER: 1.28`).

> [!WARNING]
> **This is firmware for a mains-powered 240 W soldering station.** Nothing here
> is certified or supported by GEEBOON. Stock-equivalent behavior was bench-tested
> on a TC22 with **T245 tips only**; T12, C210, C115 and C470 cartridges, `AT`
> serial and thermometer-calibrated operation are unverified. A wrong image, a
> mismatched cartridge or a bad thermal calibration can destroy tips, the station,
> or the board you are working on. Read [flashing on Linux](docs/flashing_on_linux.md)
> before writing anything to the device, and keep a factory image on hand.

*Not affiliated with GEEBOON.* Licensing is split — see [NOTICE](NOTICE) before
you reuse anything here.

**v1.28 Reconstruction Status (Git tag `v1.28`):** The C/assembly source
reconstruction of stock **v1.28** is complete for project purposes, passes all
isolated and full-system Unicorn differential checks (`make verify-reconstruction && make verify`),
and was confirmed on physical TC22 hardware with T245 tips. See
[the reconstruction record](docs/V128_RECONSTRUCTION.md) for verified runtime
recovery, remaining ARMCC vs. GCC codegen caveats, and untested cartridge/serial
scope.

**v1.31 Custom Firmware (tag `v1.31`, emulator-verified and hardware-flashed):**
Adds Graph theme + Scalding Protection defaults, a non-destructive settings
migration for existing v1.28/v1.30 flashes, the decluttered Theme 1 header,
right-to-left strip chart, scalding/fault cards, and a menu/dialog wording and
help-text overhaul. See [the v1.31 implementation record](docs/V131_CHANGES.md).
USB serial logging is explicitly out of scope for v1.31.

---

## Licensing, provenance and status

Three kinds of material live in this repository and they do **not** share a license:

- **This project's own work** — `src/`, `reconstruction/`, `tools/`, `tests/`,
  `docs/`, `reference/` — is **MIT** licensed ([LICENSE](LICENSE)).
- **GEEBOON's firmware and tools**, mirrored unmodified because GEEBOON only
  distributes them through Google Drive and Baidu share links, is **not**
  covered by that license. Copyright stays with GEEBOON; the copies are included
  on the same tolerated-mirror basis as the other community archive, unmodified
  and with hashes recorded in [firmware/README.md](firmware/README.md).
- **Patched builds and extracted asset tables** are derivative of GEEBOON's
  image. The patch scripts are MIT; the resulting binaries are not ours to license.

[NOTICE](NOTICE) spells out exactly which file is in which category, and records
the unresolved status of the instruction-derived source. If you are a rights
holder and want something taken down, open an issue.

The stock v1.28 image is the immutable reference for everything here. Verify it
before trusting any build or comparison:

```bash
sha256sum -c firmware/SHA256SUMS
# d32587afc1933f8d40611ce8b76ea0dbeda20cd246104a4bfae17553427e6b15  firmware/stock/TC24_TC22_1.28_20260509.bin
```

That hash matches GEEBOON's official `HC24_TC22_1.28 20260509.zip` as distributed
through the store's Drive folder, and the copy in the
[`pwunkz14` community archive](https://github.com/pwunkz14/Geeboon-HC24-TC22-TA305-HA310-firmware).

### What is and is not verified

Verified: emulator parity across the differential, E2E, full-system and screen
suites; physical flashing on a TC22; T245 tips at the bench.

Not verified: T12, C210, C115 and C470 cartridges, the `AT` serial protocol,
thermometer-measured calibration, and GCC-vs-ARMCC `.text` byte identity. Do not
read "reconstruction complete" as "safe on every cartridge".

---

## Project Structure

- `firmware/stock/` — Unmodified official `v1.28` binary (`TC24_TC22_1.28_20260509.bin`, `369,152` bytes) and release notes. Mirrored vendor material; see [firmware/README.md](firmware/README.md) for provenance and hashes.
- `firmware/patched/` — Tested & verified patched builds (`fw_1.29_scroll_fix.bin`, `fw_1.30_declutter.bin`).
- `tools/` —
  - `patch_v128.py`: Reproducible binary patcher for `v1.28` (graph scroll-direction fix, `--declutter-graph` header overhaul, and `AppVER` bump).
  - `flash_tc22.sh`: Safe Linux flashing helper using `mcopy` (`mtools`) to avoid kernel `vfat` `-o flush` premature directory updates.
  - `GBN_MAKER.exe`: Official Geeboon `.bin` → `.gbn` theme wrapper (background image + 5 RGB565 colors + CRC32). Mirrored vendor tool, not MIT licensed.
- `docs/` —
  - [V128_RECONSTRUCTION.md](docs/V128_RECONSTRUCTION.md): Active binary-recreation objective, instruction evidence, staged recovered runtime and verification limits.
  - [V131_CHANGES.md](docs/V131_CHANGES.md): v1.31 custom-firmware deltas, defaults/migration rules, v1.31 test coverage and hardware bench checklist.
  - [VERIFICATION_WORKFLOW.md](docs/VERIFICATION_WORKFLOW.md): fast-loop vs full-matrix commands, build/logs test logging, serialized suites, and the pre-change delta audit.
  - [V132_USB_DEBUG_PLAN.md](docs/V132_USB_DEBUG_PLAN.md): v1.32 USB CDC debug-channel plan, bootloader/recovery model, memory constraints, phased milestones and open decisions.
  - [V132_USB_BRINGUP_FINDINGS.md](docs/V132_USB_BRINGUP_FINDINGS.md): bring-up result — USB VBUS raises PC13, whose firmware boot/reset path resets into the bootloader; the F303 USBFS core is correct and the remaining issue is USBFS attach.
  - [GD32F303RET6_PINOUT.md](docs/GD32F303RET6_PINOUT.md): LQFP64 pinout diagram and full used/unused pin audit with alternate functions.
  - [V132_USB_PROTOCOL.md](docs/V132_USB_PROTOCOL.md): COBS-framed USB debug protocol, snapshot/stream/CMD/BOOT messages and host tool.
  - [flashing_on_linux.md](docs/flashing_on_linux.md): How `GEEBOON-MSD` (`0484:5722`) behaves on Linux, why `cp` / `dd oflag=sync` fail, and the verified `mcopy` procedure.
  - [memory_map_and_addresses.md](docs/memory_map_and_addresses.md): MCU architecture, flash layout, verified function addresses, RAM globals, and patch offsets.
  - [HANDOFF_1FOR1_PARITY.md](docs/HANDOFF_1FOR1_PARITY.md): Live agent handoff guide, build/test matrix, and step-by-step instructions to finish 1-for-1 `v1.28` C parity.
- `tests/` — Function differential tests (`test_differential.py`), isolated sensor/UI emulation (`test_e2e_unicorn.py`), dual-VM system tests (`test_full_system_diff.py`), v1.31 acceptance checks (`test_v131_ui.py`), pixel comparisons (`verify_screens_parity.py`), and binary/vector audits (`verify_build.py`). Run all checks with `make verify` (use `.venv` with `reconstruction/requirements.txt`; 2.1.4 fails the emulator guard).
- `reference/v128.json`, `tools/stock_reference.py` — Pinned stock SHA-256, initial audited runtime/clock ranges, and reproducible disassembly/inventory generation.
- `reconstruction/` — Instruction-derived stock runtime/port, startup, clock, preset and scatter recovery, now linked into the application; restoring named source data remains pending. `make verify-reconstruction` runs its independent byte-level SRAM differential tests.
- `src/` — In-progress C reconstruction of the `v1.28` firmware. The previous mapping covers `316/316` `bl` targets in `0x08028B68–0x08038FFF`; mapping and successful builds do not establish complete behavioral parity:
  - `tc22_hw.h`, `lcd.h`: Hardware register map, structs (`tc22_settings_t`, `tc22_pid_ctrl_t`, `tc22_master_ctrl_t`), and LCD API prototypes.
  - `startup.c`, `main.c`, `rtos_libc.c`: Reset/data initialization, `main()`, task entry points, fan hysteresis and substitute C library helpers. The recovered kernel/port is in `reconstruction/`.
  - `hal_drivers.c`, `flash_cfg.c`: SPL/HAL peripheral drivers (GPIO, RCC, EXTI, TIM, NVIC, ADC, DMA, BKP, Flash) and internal flash settings persistence (`0x08032650`, `0x080322B8`).
  - `pid.c`, `heater_pwm.c`, `thermocouple.c`, `adc_power.c`, `adc_cal.c`: Discrete PID controller (`0x0802E966`), `TIM0` PWM & ISRs (`0x0802E3A4`/`0x0802E3DE`), thermocouple/tip thermal guard & calibration (`0x0802AD28–0x0802F1F0`), 500-sample DMA RMS power/resistance (`0x08031B1E`), and stand/tilt sensors + NTC lookup (`0x0802F900–0x08030152`, `0x08032ACC`).
  - `tool_state.c`, `input.c`, `buzzer.c`, `comm.c`: Run/Sleep/Standby state machine (`0x0802F1FE`), encoder/key polling (`0x0802C950`), TIM4 buzzer (`0x08036770`), and AT serial/USB protocol parser (`0x08036B08–0x0803720C`).
  - `lcd.c`, `ui_main.c`, `ui_menu.c`, `ui_graph.c`: Parallel 8080 bus, font/glyph renderer (`0x0802A118–0x0802A9D0`, `0x0802C2A0`), UI dispatcher/numeric/main screens (`0x08033A90–0x08034670`), settings menu/dialogs/About (`0x08037336–0x08037898`), and Graph screen (`0x08029434`).

---

## Quick Start: Patch & Flash on Linux

1. **Generate a patched binary:**
   ```bash
   ./tools/patch_v128.py firmware/stock/TC24_TC22_1.28_20260509.bin firmware/patched/fw_1.29_scroll_fix.bin --minor-ver 29
   ```
2. **Plug the TC22 into USB-C** (wait for `USB ON` on the screen) and flash:
   ```bash
   ./tools/flash_tc22.sh firmware/patched/fw_1.29_scroll_fix.bin TC22_129.BIN
   ```
3. **Wait for `UPDATA SUCCESS! PLEASE UNPLUG USB.`** (`BIN 181`), then unplug USB-C to reboot.

---

## Historical patch and reconstruction milestones

The build hashes and emulator pass claims below predate the recovered runtime.
See [V128_RECONSTRUCTION.md](docs/V128_RECONSTRUCTION.md) for active evidence and remaining work.

- [x] **Bootloader & Flash Safety:** Confirmed `GEEBOON-MSD` (`0484:5722`) lives in `0x08000000–0x0800BFFF` (48 KB), separate from the application linked at `0x0800C000`.
- [x] **Linux Flashing Workflow:** Verified `mcopy` (`MTOOLS_SKIP_CHECK=1`) writes all 180+ blocks cleanly (`BIN 181` → `UPDATA SUCCESS!`).
- [x] **v1.29 Scroll Fix:** Fixed backwards rolling plot (`x = 299 - sb` → `x = 20 + sb`) and bumped `AppVER` to `1.29`; verified on hardware.
- [x] **v1.30 Graph Screen Declutter:** `fw_1.30_declutter.bin` built (`--declutter-graph`) and verified on hardware; replaces dense telemetry table with large 80 px Temp (`C`) + Power (`W`) readouts above the graph.
- [x] **C reconstruction builds:** Normal and heater-disabled images compile without warnings; `make syntax-check` and `tests/verify_build.py` pass. Both images are complete 369,152-byte images ending at `0x08066200`, including the exact stock style (`0x08040900`) and background (`0x08040A00..0x080661FF`) partitions.
- [x] **State-machine continuation:** Stock fault handling, Run/Sleep/Standby branches, wake conditions, thermal-guard cadence, power ramp, persistence, and timer boundaries restored. Differential tests pass 268 scenarios, including repeated-call sequences.
- [x] **Closed-loop emulation:** Corrected the synthetic current-sensor calibration; E2E passes.
- [x] **Handoff verification queue:** All 8 function-test groups, the original 7 system tests, 45 screen cases (zero pixel differences), and the closed-loop E2E pass. The scatter-integrated build adds an eighth normal-image active-heating parity test. System tests confirm language in both VMs and compare completed frames. See [the reconstruction record](docs/V128_RECONSTRUCTION.md) for current evidence and limits.
- [x] **Complete firmware parity and T245 hardware baseline (`v1.28` tag):** The recovered stock kernel, peripheral/ADC/DMA timing fixes, and named C assets pass `make verify-reconstruction && make verify`, and physical testing on TC22 hardware with T245 tips matched stock `v1.28`. Recorded caveats (GCC 9.2.1 vs. original ARMCC `.text` non-identity; `T12`/`C210`/`C115`/`C470`, `AT` serial, and thermometer-measured calibration not bench-verified) remain documented in [the reconstruction record](docs/V128_RECONSTRUCTION.md).

- `docs/FLASH_TEST_READINESS.md` — final hashes and no-heater bench sequence.
