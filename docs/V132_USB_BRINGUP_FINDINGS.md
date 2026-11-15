# TC22 v1.32 USB bring-up findings

Date: 2026-11-14
Branch: `feat/v132` (`f4fc30f` at the time of this record)
Status: **blocked by board/boot-path behavior; no v1.32 USB release.**

## Confirmed hardware (2026-11-15)

- MCU: **GD32F303RET6** (Cortex-M4F, 512 KB flash, 64 KB SRAM, LQFP64).
- USB: **USBFS OTG FS at `0x50000000`, IRQ 67** is the correct controller.
  The earlier classic-USBD hypothesis (IRQ 19/20, `0x40005C00`) is ruled out.
  The v1.32 vendor USBFS stack was the right peripheral; the failure is in
  attach/init or the board's VBUS path, not the core selection.
- 4-pin header labeled `JTAG`: almost certainly the SWD programming header
  (SWDIO/SWCLK/GND plus 3.3 V reference). Pinout to be confirmed with a meter.
- `CC6903SO ELC-20A` (8-pin): Hall-effect current sensor, 20 A class.
- `HYG210P06` (8-pin): P-channel MOSFET, power-switching device.
- Board marking: `26132 TC22 20240708`.
- Neither the current sensor nor the P-MOSFET is a USB controller; they are
  power/heater-path parts and should not be disturbed for USB work.

## Result

With the station running the application and AC power on, connecting **USB
VBUS alone** (a 5 V wall charger, no USB host/data) makes the station leave the
application and display the `GEEBOON-MSD` bootloader `USB OK` screen. Linux then
enumerates `0484:5722` (`GEEBOON Upgrade Tool`). This happens:

- with the full v1.32 polled USBFS CDC image (no `1209:0001` ever appears),
- with the USB transport **compiled out** of the application,
- after disabling/clearing the inherited USBFS IRQs 42/67 **and** the classic
  USBD IRQs 19/20 in the NVIC,
- with a charger that provides no USB data at all.

The VBUS-only test is decisive: the reset is caused by the board's USB
power/boot path, not by the CDC stack, descriptors, polling, or an inherited
USB interrupt.

A **data-only cable** (VBUS blocked, D+/D-/GND/CC passed) does **not** reset
the station; the app keeps running. With the USB-disabled diagnostic image,
Linux then saw a full-speed device attach but no enumeration (expected: no USB
code). With the v1.32 USBFS CDC image, Linux saw **no attach at all** while the
app stayed healthy. That points at the USBFS init/D+ pull-up (VBUS-dependent
PHY or a connect-sequence issue), not at a CPU reset.

## What was tried

1. **v1.32 Phase 1** (`ce416c5`): vendor GD32F10x USBFS device stack + CDC ACM,
   120 MHz PLL/2.5, VID:PID `1209:0001`, polled from `Task_Comm`.
   - Built and passed the full emulator gate (`make verify` 2026-11-14 22:11).
   - Flashed the heater-disabled dry-run image; host never saw `1209:0001`.
   - Plugging USB while the app ran produced the bootloader identity `0484:5722`.
2. **NVIC cleanup** (`f4fc30f`): disable/clear USBFS IRQ 42/67 before init.
   - Rebuilt, full gate passed, flashed dry-run.
   - Still reset to the bootloader on USB insertion.
3. **USB-disabled diagnostic**: `usb_debug_init()` returns after clearing
   inherited NVIC lines; all USB code is compiled out, heater disabled.
   - Still reset to the bootloader on USB insertion.
4. **Classic USBD IRQ clear**: added IRQ 19/20 (USB_HP/USB_LP) to the NVIC
   clear, because docs describe the MCU as GD32F103/STM32F103-compatible and
   the classic USBD lives at `0x40005C00` with IRQ 20 (vector 36 is
   `UsageFault_Handler` in the app table).
   - Still reset to the bootloader on USB insertion.
5. **Reset-cause digit** (LCD, diagnostic build): RCC_CSR flags.
   - After a full AC power cycle with USB unplugged, the display showed `3`
     (NRST pin), consistent with normal AC power-on.
   - After a USB-triggered reset, the bootloader's own exit/software reset can
     set `SFT` (`1`), so the digit is not a clean measure of the original USB
     reset cause. The VBUS-only test is the reliable observation.

## Interpretation

The station appears to treat USB VBUS as a bootloader-entry condition at the
hardware/reset level. The application cannot veto it from firmware: even with
no USB code and no USB IRQ enabled, VBUS resets the MCU, the bootloader runs,
sees USB, and stays in MSD mode.

The MCU is now confirmed as **GD32F303RET6**, so the USBFS controller at
`0x50000000`/IRQ 67 is the correct one. The app-side no-attach needs to be
debugged at the USBFS/PHY level (clock, `GCCFG`/VBUS sensing, D+ pull-up,
`usbd_connect`, PA11/PA12), not by replacing the core. The data-only result
also suggests the USBFS PHY or pull-up may require VBUS; confirm this with SWD
before deciding whether a data-only cable can ever carry app USB.

## Next steps (hardware/SWD)

1. **Non-invasive checks before disassembly**
   - Continuity/voltage: USB VBUS to NRST, BOOT0, the 3.3 V rail, and any reset
     supervisor/transistor. Look for a diode-OR or a VBUS-detect reset circuit.
   - Try a **data-only cable / USB power blocker** (VBUS cut, D+/D- passed)
     from the PC. The station is self-powered; if it then enumerates, that is a
     hardware workaround. Some hosts will not enumerate without VBUS, so a
     negative result is not conclusive.
   - Try a USB isolator only if it does not pass VBUS to the device side.
2. **SWD**
   - Read and back up the 48 KB bootloader at `0x08000000..0x0800BFFF` before
     any erase; never overwrite it.
   - Inspect the bootloader's vector table, USB peripheral base/clock/IRQ,
     descriptor strings, and the VBUS/boot decision.
   - Halt at reset after a USB insertion and read RCC_CSR and the USB/GPIO
     state to confirm whether the reset is NRST/POR or a software reset.
   - Confirm the MCU part marking and USB core (USBD vs USBFS).
3. **Options**
   - Hardware mod to remove the VBUS→reset/boot coupling (cut trace, add a
     diode/switch), then bring up the correct USBD/USBFS CDC stack.
   - Or accept bootloader-only USB and use UART/SWD for debug.
   - Do not ship the Phase 1 USBFS CDC image as-is.

## Repository state

- Phase 1 and the NVIC cleanup are committed on `feat/v132`; the
  diagnostic-only edits (USB-disabled target, reset-cause display, IRQ 19/20
  test) were reverted to keep the branch clean.
- The v1.31 tag remains the last hardware-verified release.
- The station should be restored to v1.31 (or a non-USB build) after the
  hardware/SWD investigation; the diagnostic image is heater-disabled and
  shows a reset digit for 5 s at boot.
