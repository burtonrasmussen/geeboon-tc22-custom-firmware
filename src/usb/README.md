# TC22 USBFS CDC ACM transport (v1.32 Phase 1)

Polled USBFS CDC ACM device for the TC22/HC24 debug port. The USBFS interrupt
is **not** enabled in the NVIC: `usbd_isr()` runs from `usb_debug_poll()` in the
1 ms communication task. There is no VTOR change, no vector-table change and no
bootloader interaction.

## Public API (`usb_debug.h`)

| Function | Context |
|---|---|
| `usb_debug_init()` | task context, after `Clock_Init()` and scheduler start |
| `usb_debug_poll()` | communication task, once per 1 ms |
| `usb_debug_write(const char *)` | communication task, non-blocking |
| `usb_debug_tx_dropped()` / `usb_debug_rx_dropped()` | any task |
| `usb_debug_is_configured()` | any task |

USB configuration is wired in `src/main.c`:

```c
void Task_Comm(void *arg) {
    UART_Init(115200U);
    usb_debug_init();
    for (;;) {
        UART_PollComm();
        usb_debug_poll();
        vTaskDelay(1U);
    }
}
```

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
| Bulk packet | 32 bytes (see RAM note) |
| Max power | 100 mA |

## Vendored GD32F10x USBFS library

Source: `CommunityGD32Cores/gigadevice-firmware-and-docs`, branch `main`,
`GD32F10x/GD32F10x_Firmware_Library_V2.2.2/` (commit
`293867ee9d8ae49f47a7c08892e126480fa8c00e`, 2022-03-29), path
`Firmware/GD32F10x_usbfs_library/` plus
`Examples/USBFS/USB_Device/cdc_acm/`.

License: BSD-3-Clause. The GigaDevice copyright headers are retained in every
vendored file; see `NOTICE` and `src/usb/gd32/LICENSE.BSD-3`.

### Files

Headers: `drv_usb_regs.h`, `drv_usb_core.h`, `drv_usb_dev.h`,
`drv_usbd_int.h`, `drv_usb_hw.h`, `usbd_core.h`, `usbd_enum.h`,
`usbd_transc.h`, `cdc_acm_core.h`, `usb_cdc.h`, `usb_ch9_std.h`.

Sources: `drv_usb_core.c`, `drv_usb_dev.c`, `drv_usbd_int.c`, `usbd_core.c`,
`usbd_enum.c`, `usbd_transc.c`, `cdc_acm_core.c`.

Not vendored: SPL (`gd32f10x.h`), host/OTG code, other device classes.

### Local patches (all marked `TC22` in the source)

1. **SPL removal.** `src/usb/include/usb_conf.h` replaces the vendor
   `usb_conf.h`; it defines `__IO`, `__STATIC_INLINE`, `__packed`, `BIT`,
   `BITS`, the FIFO sizes and device-mode selection. System clock, USB clock,
   reset, PA11/PA12 and the delays are implemented with direct registers in
   `usb_debug.c`. The GD32 example's 48/72/96 MHz `usb_rcu_config()` is replaced
   by the 120 MHz `/2.5 = 48 MHz` case (`RCU_CFG0.USBFSPSC = 2`).
2. **RAM trim (the stock heap is full).** `transc_in/out` use
   `USBFS_MAX_EP_COUNT` (4) instead of `USBFS_MAX_TX_FIFOS` (15); the
   `usb_core_regs` instance keeps only device registers and four FIFO windows;
   unused host channel/port pointers, unused `usb_core_basic` fields, the DMA
   address word and five unused class callbacks are removed. `usb_core_driver`
   is 300 bytes instead of >900.
3. **No `.data`.** `cdc_desc` is `const` (`.rodata`); `cdc_class` and
   `serial_string` are zero-initialised and filled at runtime by
   `cdc_acm_desc_init()` / `serial_string_get()`; the FIFO-size table is
   `const`. The image's `.data` section remains exactly zero bytes.
4. **CDC buffers.** `USB_CDC_RX_LEN` and `USB_CDC_DATA_PACKET_SIZE` are 32.
   TX ring is 40 bytes in `usb_debug.c`. This is a deliberate reduction from
   the planned 64-byte packets to fit SRAM.
5. **String table.** `usb_desc_str.unicode_string` is 12 entries (longest
   string is `USB Debug`); string requests are bounded by `USB_STRING_COUNT`.
6. **No low-power sleep.** The vendor `pmu_to_deepsleepmode()` calls are
   removed (USB_LOW_POWER is 0 and the SPL PMU API is not linked).
7. **Packed FIFO access.** GCC ignores `__packed` on pointer types; the two
   FIFO accesses use a packed 32-bit struct instead.
8. **Unused parameters** in the CDC init/deinit callbacks are explicitly cast
   to void, so `-Wall -Wextra` is clean.

## SRAM budget (pinned GCC 9.2.1, both images)

| Region | Size | Notes |
|---|---:|---|
| `.data` | **0 B** | required: image load ends at the background asset |
| `.bss` | 372 B | stock 12 B + USB core 300 B + serial 26 B + class table 28 B + misc |
| `.usb_bss` | 116 B | `g_usb` 60 B + `usb_cdc_handler` 56 B |
| Free after `.bss` | 20 B | `0x20003CF4 .. 0x20003D08` before the 512 B MSP reserve |
| Free in USB gap | 4 B | `0x20003B7C .. 0x20003B80` |
| FreeRTOS heap | ~16 B | effectively exhausted by the five stock tasks; **no heap use** |

The USB state is placed in the stock-unused 120-byte gap
`0x20003B08..0x20003B80` through a separate NOLOAD `USBRAM` region in
`tc22_app.ld`. Moving `.data`/`.bss` there would break the reset/relocation
audits, so only `.usb_bss` uses the gap. `usb_debug_init()` clears the gap at
runtime; the stock startup leaves it untouched.

The 1 ms communication task stack is 128 **words** (512 bytes), not 128 bytes;
no stack change was needed. The UART path and USB path run sequentially, so
the deepest of the two (UART, ~350-400 bytes) sets the requirement.

## Known risks / next hardware test

- Enumeration is serviced at 1 ms, so control transfers can NAK/retry. Linux
  retries; measure enumeration time and unplug/replug on hardware.
- 32-byte bulk packets (not 64) reduce throughput; enough for the Phase 1
  banner/echo, not for high-rate telemetry.
- Only ~24 bytes of static RAM remain. Phase 2/3 telemetry needs a RAM budget
  decision (e.g. trim UI stack, extend the vector table and move USB state, or
  reduce rings).
- The 120 MHz `/2.5` USB clock and the vendor FIFO mapping still need physical
  confirmation: `lsusb` should show `1209:0001 TC22 USB Debug`, then
  `/dev/ttyACM0` should echo and print the banner.
- The USBFS IRQ must stay disabled; `usbd_isr()` is polled. Do not add
  `USBFS_IRQHandler` without extending the vector table.
