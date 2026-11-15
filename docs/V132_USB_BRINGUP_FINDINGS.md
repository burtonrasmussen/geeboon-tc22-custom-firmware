# TC22 v1.32 USB bring-up findings

Date: 2026-11-14
Branch: `feat/v132` (`f4fc30f` at the time of this record)
Status: **blocked by board/boot-path behavior; no v1.32 USB release.**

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

This also means the exact USB controller is still unconfirmed:

- The GD32F10x/F30x **USBFS** is at `0x50000000` with IRQ 67.
- The classic **USBD** (STM32F103-style) is at `0x40005C00` with IRQ 20.
- The board docs say GD32F103/STM32F103-compatible, which favors the classic
  USBD. The vendor USBFS stack used in Phase 1 may therefore target the wrong
  core. It is not the cause of the reset, but it would need to be replaced or
  revalidated if the VBUS block is ever removed.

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
