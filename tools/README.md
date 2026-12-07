# TC22 Tools

## User-Facing Station Tools
- **`tc22_studio.py`** — Tkinter desktop GUI for live monitoring, editing all station/tool/tip settings, per-tip Quick Presets, and one-click docked tip tuning with Temperature & Power curves:
  ```bash
  python3 tools/tc22_studio.py
  ```
- **`tc22_usb.py`** — Core USB debug/telemetry/config Python library and CLI.
- **`tc22_cal_probe.py`** — Dual-USB TC22 + ESP32-C3 (Hakko 191-212) tip temperature/R_tip calibration and JSON backup/restore CLI.
- **`flash_tc22.sh`** — Safe `mtools`/`mcopy` flashing helper for the `GEEBOON-MSD` bootloader.

## Subdirectories
- **`verify/`** — Build, parity, image-diff, and test-harness scripts invoked by `Makefile`.
- **`bench/`** — Offline bench-capture analysis (`analyze_bench.py`) and closed-loop DOB simulator (`sim_dob.py`).
- **`legacy/`** — Historical v1.28 reverse-engineering/patching scripts and stock Windows `GBN_MAKER.exe`.
- **`toolchain/`, `uv-python/`, `bin/`** — Ignored local ARM GCC toolchain and Python runtime used by `Makefile` and `.venv`.
