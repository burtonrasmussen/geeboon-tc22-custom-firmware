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

## Critical finding: PC13 is the boot/reset trigger (firmware)

`Encoder_Init()` configures **PC13** as an input with pull-down.
`Input_DispatchEncoder()` (called from the 10 ms input task) counts while PC13
is high; at **101 ticks (~1.01 s)** it writes `SCB->AIRCR = SYSRESETREQ` and
resets the MCU. The bootloader then runs and, with USB present, stays in
`GEEBOON-MSD`.

This is almost certainly the USB VBUS/bootloader path: the board couples
VBUS to PC13 (directly or through a divider), and the **application resets
itself**. It is not a hardware reset. Trace PC13 (pin 2) to the USB VBUS/5 V
node or boot button to confirm the net. The wall-charger test (VBUS only → reset) and the data-only test
(no VBUS → no reset) both fit this exactly.

Consequences:

- App-mode USB is feasible by **conditioning or disabling this PC13 reset**
  (or requiring a long deliberate button hold), while keeping the power-off +
  USB bootloader recovery path and `sys+update;`.
- The F303's **USBFS** controller is the correct peripheral; no USBD rewrite or
  hardware VBUS mod is required to get past the reset.
- The remaining app-side issue is the USBFS attach/init (the v1.32 stack did
  not attach over data-only), which is a separate USBFS library/clock/pull-up
  problem.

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

The VBUS-only test is decisive: VBUS raises PC13, and the app's own
`Input_DispatchEncoder()` resets the MCU after ~1.01 s. The CDC stack,
descriptors, polling and inherited USB interrupts are not the trigger.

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

The station treats PC13 high for ~1 s as a bootloader-entry request. VBUS is
coupled to PC13, so the application resets itself; this is firmware behavior
that can be changed. With the PC13 reset conditioned, normal USB (VBUS present)
can be used without entering the bootloader. The power-off + USB recovery path
is independent: the bootloader runs before the app and still sees VBUS.

The MCU is now confirmed as **GD32F303RET6**, so the USBFS controller at
`0x50000000`/IRQ 67 is the correct one. The app-side no-attach needs to be
debugged at the USBFS/PHY level (clock, `GCCFG`/VBUS sensing, D+ pull-up,
`usbd_connect`, PA11/PA12), not by replacing the core. The data-only result
also suggests the USBFS PHY or pull-up may require VBUS; confirm this with SWD
before deciding whether a data-only cable can ever carry app USB.

## Next steps

1. **Confirm the PC13 net**: with the case open, check continuity from PC13
   (pin 2) to the USB VBUS/5 V node (directly or through a divider) and to any
   boot button. This confirms the trigger and whether a long-press button
   exists.
2. **Condition the reset**: in a v1.32 test build, ignore PC13 while USB is
   present, or require a much longer deliberate hold. Keep the power-off + USB
   bootloader entry and the `sys+update;` path. Then test normal USB (VBUS
   present) and confirm the app no longer resets.
3. **Fix USBFS attach**: replace the GD32F10x USBFS library with the
   GD32F30x USBFS library and re-test; the MCU is F303. SWD can inspect
   `DCTL`, `GCCFG`, `GUSBCFG`, `GRSTCTL` and PA11/PA12 if it still does not
   attach.
4. **SWD (optional but useful)**
   - Read and back up the 48 KB bootloader at `0x08000000..0x0800BFFF` before
     any erase; never overwrite it.
   - Inspect the bootloader's vector table, USB peripheral base/clock/IRQ,
     descriptor strings, and the VBUS/boot decision.
   - Halt at reset after a USB insertion and read RCC_CSR and the USB/GPIO
     state to confirm whether the reset is NRST/POR or a software reset.
   - Confirm the USBFS register state and the PC13/VBUS net; the MCU is
     confirmed GD32F303RET6, so USBFS is the correct core.
5. **Options**
   - Ship the PC13-conditioned app + USBFS CDC if attach is fixed.
   - Or accept bootloader-only USB and use UART/SWD for debug.
   - Do not ship the Phase 1 image as-is.

## Repository state

- Phase 1 and the NVIC cleanup are committed on `feat/v132`; the
  diagnostic-only edits (USB-disabled target, reset-cause display, IRQ 19/20
  test) were reverted to keep the branch clean.
- The v1.31 tag remains the last hardware-verified release.
- The station should be restored to v1.31 (or a non-USB build) after the
  hardware/SWD investigation; the diagnostic image is heater-disabled and
  shows a reset digit for 5 s at boot.
