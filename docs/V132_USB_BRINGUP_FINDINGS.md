# TC22 v1.32 USB bring-up findings

Date: 2026-11-14
Branch: `feat/v132` (`f4fc30f` at the time of this record)
Status: **USBD CDC validated on hardware; v1.32 release packaging pending.**

> **Hardware correction (2026-11-15):** The F303RET6 is a **GD32F30x HD**
> part, not CL. Its device USB is the classic **USBD at `0x40005C00`, IRQ 20**,
> on PA11/PA12 (`USBDM/USBDP`). `USBFS` at `0x50000000`/IRQ 67 exists only on
> **GD32F30x_CL** parts and is not the TC22 peripheral. The USBFS experiment
> below is kept as a failed path; app USB must use USBD. The PC13/VBUS finding
> and data-only result remain valid.


## Final hardware result (2026-11-15)

The correct GD32F30x **USBD** stack is now running in the normal v1.32 image.

- Image: `build/tc22_fw.bin`, 369,152 B, SHA-256
  `744e142691569437f760a4fdeee238f8b7fa5d12a61e5dde8ad5da5583c45b75`.
- Flashed through `GEEBOON-MSD` (`MCOPY_OK`), full `make verify` passed before
  the flash (9/9 full-system, 45/45 screen parity, all audits).
- On a normal USB cable the host enumerates **`1209:0001`**, creates
  **`/dev/ttyACM0`**, and a `V132OK` echo returns exactly.
- PC13 is ignored for auto-reset (the VBUS/bootloader trigger); USBD is
  started lazily by the 10 ms input task when PC13/VBUS is high, so boot has no
  USB delay.
- **Bootloader entry is now power-off + USB (or `sys+update;` over UART).**
  Plugging USB into the running app no longer resets it.
- The chip remains **RDP level 1**; the bootloader/app flash is not readable
  via SWD. Leave RDP and the bootloader untouched. The stock update path still
  works.

The former USBFS path is retained in history as a failed experiment; it was a
CL-only peripheral. The 48 KB bootloader dump attempt and SWD work are closed.

## Confirmed hardware (2026-11-15)

- MCU: **GD32F303RET6** (Cortex-M4F, 512 KB flash, 64 KB SRAM, LQFP64).
- USB: **classic USBD at `0x40005C00`, IRQ 20**, on PA11/PA12
  (`USBDM/USBDP`). `USBFS` at `0x50000000`/IRQ 67 is CL-only and is not
  present/used on this HD part. The v1.32 USBFS stack targeted the wrong
  peripheral, which is why D+ never attached.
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
- The F303's **USBD** controller is the correct peripheral; it is the same
  core the bootloader uses. A USBD CDC stack (not USBFS) is required.
- The remaining app-side work is the USBD port: APB1 USBEN/USBRST, IRQ 20
  (vector 36), PA11/PA12, PMA, and CDC descriptors.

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

The MCU is **GD32F303RET6**, a GD32F30x **HD** part. Its device USB is the
classic **USBD** at `0x40005C00`/IRQ 20, matching the bootloader. The v1.32
USBFS stack was aimed at a CL-only peripheral, so no attach was possible; the
fix is a USBD CDC port, not more USBFS debugging. USBD IRQ 20 is vector 36,
inside the 76-entry table, so a real interrupt handler is possible without
VTOR changes.

## Next steps

1. **Confirm the PC13 net**: with the case open, check continuity from PC13
   (pin 2) to the USB VBUS/5 V node (directly or through a divider) and to any
   boot button. This confirms the trigger and whether a long-press button
   exists.
2. **Condition the reset**: in a v1.32 test build, ignore PC13 while USB is
   present, or require a much longer deliberate hold. Keep the power-off + USB
   bootloader entry and the `sys+update;` path. Then test normal USB (VBUS
   present) and confirm the app no longer resets.
3. **Port USBD CDC**: replace the USBFS stack with the GD32F30x **USBD**
   library + CDC ACM. Use APB1 USBEN/USBRST, USBFSPSC /2.5, PA11/PA12, IRQ 20
   (vector 36), PMA. Test `1209:0001` with the PC13-bypassed image.
4. **SWD (optional but useful)**
   - Read and back up the 48 KB bootloader at `0x08000000..0x0800BFFF` before
     any erase; never overwrite it.
   - Inspect the bootloader's vector table, USB peripheral base/clock/IRQ,
     descriptor strings, and the VBUS/boot decision.
   - Halt at reset after a USB insertion and read RCC_CSR and the USB/GPIO
     state to confirm whether the reset is NRST/POR or a software reset.
   - Confirm the USBD register state and the PC13/VBUS net; the MCU is
     confirmed GD32F303RET6 HD, so USBD is the correct core.
5. **Options**
   - Ship the PC13-conditioned app + USBD CDC if attach is fixed.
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
