# TC22 v1.32 — GD32F30x classic USBD migration

Date: 2026-11-15
Branch: `feat/v132` (uncommitted working tree)
Status: **build/emulator gate passes; hardware enumeration not yet observed.**

## What changed

The GD32F10x **USBFS** (DWC2) stack under `src/usb/gd32/` was replaced with the
GD32F30x **classic USBD** device stack + CDC ACM class. The MCU is a
**GD32F303RET6 = GD32F30x HD**, whose device USB is USBD at `0x40005C00`
(PMA `0x40006000`), IRQ **20 / vector 36**. The USBFS core at `0x50000000` /
IRQ 67 is GD32F30x_CL-only and is not touched.

Source: `CommunityGD32Cores/gigadevice-firmware-and-docs`, branch `main`,
`GD32F30x/GD32F30x_Firmware_Library_V2.1.2/`:
`Firmware/GD32F30x_usbd_library/{usbd,device,class/device/cdc}` and
`Examples/USBD/cdc_acm/` as the glue reference. BSD-3-Clause headers retained;
see `NOTICE` and `src/usb/gd32/LICENSE.BSD-3`.

## Vector / interrupt approach

- `src/startup.c`: `g_isr_vector[36] = USB_LP_CAN1_RX0_IRQHandler`
  (`g_isr_vector` stays 76 entries; no VTOR change).
- `src/usb/usb_debug.c`: handler calls `usbd_isr()`; NVIC IRQ 20 priority
  `0xF0`, below heater (IRQ 25/27) and ADC/DMA (IRQ 47). IRQ 19/20 are disabled
  and cleared before `usbd_init()` because the bootloader uses IRQ 20.
- `usb_debug_poll()` no longer calls `usbd_isr()`; it only moves CDC bulk data
  between the 40-byte TX ring and the class buffer every 1 ms.

## Hardware glue

- `RCU_CFG0.USBFSPSC = 2` (PLL / 2.5 = 48 MHz at 120 MHz).
- `RCU_APB1EN.USBEN` / `RCU_APB1RST.USBRST` bit 23.
- PA11/PA12 set to input floating (the USBD transceiver connects to the pads
  automatically once `USBEN`/`DADDR` is set).
- A 20 ms `usb_soft_disconnect()` drives D+/D- low before init. The board's
  1.5k D+ pull-up is hardwired (the USB-disabled diagnostic still showed a
  full-speed attach), so if USB was connected while the bootloader ran the host
  may not otherwise see a new connect when the app starts.

## Preserved CDC contract

`usb_debug_init/poll/write`, drop counters and `usb_debug_is_configured`;
VID:PID `0x1209:0x0001`, `bcdDevice 0x0132`, manufacturer `TC22`, product
`USB Debug`, 12-hex-digit UID serial; banner `TC22 v1.32 USB debug`; byte echo;
CDC ACM EP1 IN bulk / EP3 OUT bulk / EP2 IN interrupt, 64-byte bulk packets.

## Build / gate results

| Target | Image bytes | `.text` | `.data` | `.bss` | `.usb_bss` | SHA-256 |
|---|---:|---:|---:|---:|---:|---|
| `make all` | 369,152 | 350,572 | 0 | 360 | 64 | `00ea51e9ed3dc5a5ee3f63bacb64549d97e8ea61a7fec33d2f30147ca275bf29` |
| `make dry-run` | 369,152 | 350,556 | 0 | 360 | 64 | `ac52e2f9761e906627d2edf8241fa5b0338c52d441353c2ff32100ab5af6384c` |
| `make usb-test-dryrun` | 369,152 | 350,500 | 0 | 360 | 64 | `4054740c90ec421ee24b2300d4b8bb10362f396da53f0f6fdbf0bd9ef6798c6e` |

`_etext` = `0x0803C064` (normal), so 18,588 bytes remain before the style asset
at `0x08040900`. `.bss` ends at `0x20003CE8`; 32 bytes remain before the
512-byte MSP reserve; 56 bytes remain in the 120-byte USB SRAM gap.

`make verify-fast`: `verify_build`, `reset_images`, `data_relocations`,
`differential`, `e2e_unicorn`, `v131_ui` and the new `v132_usb` all **PASS**.
`tests/v131_deltas.py` did not need changes because the USB work touches no
initialized data or menu strings; `tests/v132_deltas.py` records vector 36 as
the only intentional image delta. Nothing was flashed or committed.

## Most likely remaining hardware issue if D+ still fails

The board's D+ pull-up control is unconfirmed. If the 1.5k pull-up is not
hardwired but gated by an unknown GPIO, the app will never assert D+; the
bootloader would still work because it drives that gate. The soft-disconnect
above assumes a hardwired pull-up. If `lsusb` still shows nothing, trace D+
(PA12) to the pull-up/transistor and identify its control pin before changing
the stack again. A second possibility is that PA11/PA12 require AF
push-pull on this board rather than input floating, but the GD32F30x manual
states the USBD internal transceiver connects automatically once enabled, so
the pull-up gate is the stronger hypothesis.
