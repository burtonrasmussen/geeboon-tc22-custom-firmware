# TC22 USBD CDC ACM transport (v1.32)

Interrupt-driven CDC ACM device for the TC22/HC24 debug port, built on the
**GD32F30x classic USBD** controller of the GD32F303RET6 (GD32F30x HD).

| Item | Value |
|---|---|
| Controller | USBD, `0x40005C00`, PMA `0x40006000` |
| Interrupt | **IRQ 20 / vector 36** (`USB_LP_CAN1_RX0_IRQHandler`) |
| Clock | PLL / 2.5 = 48 MHz (`RCU_CFG0.USBFSPSC = 2`) |
| Clock/reset | `RCU_APB1EN.USBEN` / `RCU_APB1RST.USBRST`, bit 23 |
| Pins | PA11/PA12 USBDM/USBDP, input floating |
| NVIC priority | `0xF0`, below heater (IRQ 25/27) and ADC/DMA (IRQ 47) |
| PMA use | 384 B of 512 B (EP0 64/64, INT 8, bulk 64/64) |
| VTOR / bootloader | unchanged |

The GD32F30x_CL-only **USBFS** core at `0x50000000` / IRQ 67 is not used.

## Public API (`usb_debug.h`)

| Function | Context |
|---|---|
| `usb_debug_init()` | input task, lazily when PC13/VBUS is high |
| `usb_debug_poll()` | communication task, once per 1 ms (CDC bulk data only) |
| `usb_debug_is_initialized()` | any task |
| `usb_debug_write(const char *)` | communication task, non-blocking |
| `usb_debug_tx_dropped()` / `usb_debug_rx_dropped()` | any task |
| `usb_debug_is_configured()` | any task |

Enumeration/control transfers are serviced in the USBD interrupt. The 1 ms
task poll only drains the bulk OUT echo and starts the next bulk IN packet from
the 40-byte TX ring, so no PMA copy runs in interrupt context.

USB configuration is wired in `src/main.c`:

```c
void Task_Comm(void *arg) {
    UART_Init(115200U);
    for (;;) {
        UART_PollComm();
        usb_debug_poll();
        vTaskDelay(1U);
    }
}
```

USBD startup is lazy: `Task_InputAndFan` checks PC13/VBUS every 10 ms and calls
`usb_debug_init()` only when USB is present. This avoids a boot delay and keeps
the emulator/UI tests free of an unmodelled USB host.

On `SET_CONFIGURATION` the device queues `TC22 v1.32 USB debug\r\n`; every bulk
OUT packet is echoed back on bulk IN (Phase 1 bring-up test).

## Descriptor summary

| Field | Value |
|---|---|
| VID:PID | `0x1209:0x0001` (pid.codes development IDs) |
| Manufacturer | `TC22` |
| Product | `USB Debug` |
| Serial | 12 hex characters derived from the 96-bit UID at `0x1FFFF7E8` |
| Class | CDC ACM, 2 interfaces, `bcdDevice 0x0132` |
| Endpoints | EP1 IN bulk, EP3 OUT bulk, EP2 IN interrupt (unused notification) |
| Bulk packet | 64 bytes |
| Max power | 100 mA |

## Vendored GD32F30x USBD library

Source: `CommunityGD32Cores/gigadevice-firmware-and-docs`, branch `main`,
`GD32F30x/GD32F30x_Firmware_Library_V2.1.2/`:
`Firmware/GD32F30x_usbd_library/` (`usbd/`, `device/`,
`class/device/cdc/`) plus `Examples/USBD/cdc_acm/` as the glue reference.

License: BSD-3-Clause. GigaDevice copyright headers are retained in every
vendored file; see `NOTICE` and `src/usb/gd32/LICENSE.BSD-3`.

### Files

Headers: `usbd_lld_regs.h`, `usbd_lld_core.h`, `usbd_lld_int.h`,
`usb_ch9_std.h`, `usbd_core.h`, `usbd_enum.h`, `usbd_pwr.h`,
`usbd_transc.h`, `cdc_acm_core.h`.

Sources: `usbd_lld_core.c`, `usbd_lld_int.c`, `usbd_core.c`, `usbd_enum.c`,
`usbd_pwr.c`, `usbd_transc.c`, `cdc_acm_core.c`.

Not vendored: SPL (`gd32f30x.h`), host/OTG, USBFS, other device classes.

### Local patches (all marked `TC22` in the source)

1. **SPL removal.** `src/usb/include/usb_conf.h` defines `__IO`,
   `__STATIC_INLINE`, `__packed`, `BIT`, `BITS`, `REG32`, `USBD_BASE`,
   `USBD_RAM_BASE`, `FlagStatus`/`SET`/`RESET`. Clock, reset, PA11/PA12 and
   the delays are direct-register code in `usb_debug.c`.
2. **No `.data`.** Fixed descriptors and handler/class dispatch tables are
   `const`/`.rodata`. `cdc_class` and the 12-character serial descriptor are
   zero-initialised and filled at runtime by `cdc_acm_desc_init()`.
3. **RAM trim.** `EP_COUNT` is 4 (not 8); the serial descriptor is 26 bytes
   rather than the vendor 130-byte `usb_desc_str`; TX ring is 40 bytes.
4. **PMA copy safety.** FIFO reads/writes are byte-wise so odd-length
   transfers never read past the TX ring or perform unaligned halfword
   accesses.
5. **Attach.** The board has no GPIO-controlled D+ pull-up (the bootloader
   enumerates with the same controller), so `usbd_dp_pullup()` enables
   `USBD_DADDR.USBEN` instead of driving a pull-up pin.
6. **No low-power sleep.** `USBD_LOWPWR_MODE_ENABLE` is not defined, so the
   vendor PMU deep-sleep path is not compiled.
7. **Data callbacks.** `usb_debug_poll()` replaces the CDC data-endpoint
   callbacks with flag-only handlers so the ISR never copies PMA data or
   touches the TX ring.

## SRAM budget (pinned GCC 9.2.1)

| Region | Size | Notes |
|---|---:|---|
| `.data` | **0 B** | required: image load ends at the background asset |
| `.bss` | **360 B** | USBD core 192 + CDC handler 84 + serial 26 + class 32 + misc |
| `.usb_bss` | **64 B** | `g_usb` TX ring/state in the stock-unused gap `0x20003B08..0x20003B80` |
| Free after `.bss` | 32 B | `0x20003CE8..0x20003D08` before the 512 B MSP reserve |
| Free in USB gap | 56 B | `0x20003B48..0x20003B80` |
| FreeRTOS heap | ~16 B | effectively exhausted; **no heap use** |

The 1 ms communication task stack is 128 **words** (512 bytes). The UART path
and USB path run sequentially; the deepest of the two (UART, ~350-400 bytes)
sets the requirement.

## Known risks / next hardware test

- The D+ pull-up is assumed hardwired (bootloader evidence). If the board
  actually gates it from a GPIO, the app will never assert D+; this is the
  first thing to check if `lsusb` still shows nothing.
- PA11/PA12 are left in input-floating mode per the classic USBD transceiver
  configuration. If the F303 board requires AF push-pull, D+ will not attach.
- USB enumeration has not been observed on hardware with this stack. Do not
  claim enumeration until `lsusb` shows `1209:0001 TC22 USB Debug` and
  `/dev/ttyACM0` echoes.
