# v1.28 Flash-Test Readiness

Date: 2026-11-14  
Stock reference: `firmware/stock/TC24_TC22_1.28_20260509.bin`  
Stock identity: 369,152 bytes, SHA-256
`d32587afc1933f8d40611ce8b76ea0dbeda20cd246104a4bfae17553427e6b15`  
Load base: `0x0800C000`; image end: `0x08066200`

## Candidate images

| Image | Bytes | SHA-256 | Purpose |
| --- | ---: | --- | --- |
| `build/tc22_fw_dryrun.bin` | 369,152 | `c6b338790d0b20d730ae62631734967b18e286e95dd6fc0cad7d594aa96b3d33` | Heater-disabled bring-up candidate; PB1 forced low and PWM duty forced zero |
| `build/tc22_fw.bin` | 369,152 | `f4b0520383b5a4bdf4c62d05d91bba26f1e29cbca14b1c5d0589a7d7b0986206` | Normal reconstruction candidate; only after dry-run bring-up passes |

Both images include the exact stock style partition at `0x08040900` and the
153,600-byte background image at `0x08040A00..0x080661FF`. The reset vectors are
`0x0803679D` (dry-run) and `0x080367E5` (normal), both Thumb.

## Passed offline verification

- `tests/verify_build.py`: both images, MSP `0x20003F08`, vector table, scatter
  records, compressed RAM template, style and background partitions.
- `tests/test_reset_images.py` and `tests/test_data_relocations.py`: dirty-RAM
  reset behavior and all initialized data bytes.
- `tests/test_differential.py`: 19 differential suites, including TIM0 init
  (48-write sequence), ADC/DMA/GPIO/TIM/USART/EXTI/RCC helpers, ADC power/
  calibration, PID, thermocouple, tool state (268 scenarios), settings reset,
  buzzer and UART/comm paths.
- `tests/test_full_system_diff.py`: **8/8 in 595.8 s**, including active
  closed-loop power parity and 8080 LCD framebuffer parity.
- `tests/verify_screens_parity.py`: **45/45 cases, zero pixel differences**.
- `tests/test_e2e_unicorn.py`: isolated ambient sensor/UI pipeline. It seeds a
  known C245 detection result because its synthetic ADC values are not a hot
  tip; full-system test 04 covers real insertion and >100 C response.

## Not proven

1. **Physical hardware behavior has not been tested.** All results are Unicorn
   emulation. GPIO polarity, gate-drive timing, ADC noise, NTC calibration,
   encoder bounce, LCD timing and flash programming must be verified on a real
   board with a current-limited supply and no heater connected first.
2. **Byte identity is 300,030 / 369,152 (81.28%).** Stock assets, padding, style
   and background are exact; the reconstructed code/rodata region matches only
   2,468 / 71,380 bytes. This is a behavioral reconstruction, not a
   compiler-identical rebuild.
3. **Heater safety has not been validated physically.** The dry-run image is the
   only image that should be used for first power-on. The normal image must not
   be connected to a heater until the dry-run board passes boot, UI, encoder,
   USB/UART, fan and sensor checks.
4. Unresolved/source-parity gaps remain in several modules; see
   `docs/V128_RECONSTRUCTION.md`. Settings reset is behaviorally matched on 23
   dirty/random RAM patterns, but its implementation is a byte-level synthesis,
   not original source ordering.
5. Flash persistence writes were not exercised against real MCU flash; the
   emulator does not model erase/program timing or option-byte behavior.

## Suggested bench sequence (no heater)

1. Record the board's current flash contents and verify the stock reference
   SHA-256 before any write. Confirm the MCU is GD32F103/STM32F103-compatible
   and that the bootloader accepts a 369,152-byte application at `0x0800C000`.
2. Flash **`build/tc22_fw_dryrun.bin`** only. Use a current-limited supply.
   Do **not** connect the heater, tip, or high-voltage supply.
3. Verify boot/splash, LCD, encoder, buttons, buzzer, fan output (if safe),
   UART/USB, NTC/ambient reading, tip-detect GPIO behavior, and that PB1 stays
   low. Confirm no unexpected flash writes.
4. Exercise menus, settings persistence, and a power cycle. Re-read flash and
   compare settings behavior with stock expectations.
5. Only after the dry-run board is fully characterized, decide whether to test
   the normal image. Use a dummy load or disconnected heater first; do not
   energize a real heater without independent thermal/overcurrent protection
   and explicit authorization.

## Reproduction

```sh
make -B all dry-run
.venv/bin/python tests/verify_build.py
.venv/bin/python tests/test_reset_images.py
.venv/bin/python tests/test_data_relocations.py
.venv/bin/python tests/test_differential.py
.venv/bin/python -m unittest discover -s tests -p test_full_system_diff.py -v
.venv/bin/python tests/verify_screens_parity.py
.venv/bin/python tools/image_diff.py
```

Do not flash hardware or energize a heater autonomously from this repository.
