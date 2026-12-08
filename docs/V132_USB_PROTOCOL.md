# TC22 v1.32 USB debug protocol

Status: **implemented and exercised on hardware** (2026-11-15). Linux host
tool: [tools/tc22_usb.py](../tools/tc22_usb.py). Firmware: `src/usb/usb_protocol.c`.

## Transport

- CDC ACM, `/dev/ttyACM0`, raw 115200 (the CDC line rate is nominal).
- **COBS** framing with `0x00` as the frame delimiter.
- Max frame: **512 bytes**.
- CRC: **CRC-16/CCITT-FALSE** (poly `0x1021`, init `0xFFFF`) over the six
  header bytes plus payload.

```text
0x00 | COBS( ver=1 | type | seq:u16 | len:u16 | payload | crc:u16 ) | 0x00
```

All integers are little-endian. `seq` increases per device response; the host
may ignore it for now.

The USB layer uses **4 KB TX** and **1 KB RX** rings in the 8 KB USBRAM region
at `0x20004000`, above the stock MSP (`0x20003F08`). USBD itself is the classic
GD32F30x HD controller at `0x40005C00`, IRQ 20 / vector 36.

A human-readable banner is sent once on configuration, followed by a `0x00`
delimiter. A binary host discards it; a terminal still shows the text.

## Messages

| Type | Direction | Payload |
|---:|---|---|
| `0x01` HELLO | host → dev | `u16 host_protocol, u16 max_frame` (currently ignored) |
| `0x81` HELLO_ACK | dev → host | `u16 fw=0x0132, u16 proto, u16 max_frame, u32 caps, u16 tx_ring, u16 rx_ring` |
| `0x02` GET_INFO | host → dev | none |
| `0x82` INFO | dev → host | `u16 fw, u16 boot, u16 hw, u16 proto, u16 max_frame, u16 tx_ring, u16 rx_ring, u8 uid[12]` |
| `0x03` GET_SNAPSHOT | host → dev | none |
| `0x83` SNAPSHOT | dev → host | 36-byte snapshot |
| `0x04` SET_STREAM | host → dev | `u16 rate_hz, u16 mask` (mask reserved; rate 0 = off) |
| `0x84` STREAM_ACK | dev → host | `u16 applied_rate` |
| `0x85` STREAM | dev → host | 36-byte snapshot |
| `0x06` CMD | host → dev | `u8 cmd_id, ...` |
| `0x86` CMD_ACK | dev → host | `u8 cmd_id` |
| `0x07` PING | host → dev | arbitrary bytes |
| `0x87` PONG | dev → host | echo |
| `0x08` BOOT | host → dev | none |
| `0x88` BOOT_ACK | dev → host | none |
| `0x09` LOG | dev → host | `u8 level, ascii` (reserved for app logs) |
| `0xFF` ERROR | dev → host | `u8 code, ascii` |

Capabilities in HELLO_ACK: snapshot, stream, boot, settings. PID and tip-ID bits
are reserved so those layers can be added without changing framing.

Reserved CMD IDs: `0x01` boot, `0x02` save settings, `0x10+` PID commands,
`0x20+` tip-ID commands. Unknown IDs return ERROR.

## Snapshot (36 bytes, packed)

| Offset | Field | Scale |
|---:|---|---|
| 0 | `ms` u32 | milliseconds since USBD init |
| 4 | `set_c_x10` i16 | 0.1 °C |
| 6 | `live_c_x10` i16 | 0.1 °C |
| 8 | `power_w_x10` u16 | 0.1 W |
| 10 | `duty_permille` u16 | 0–1000 |
| 12 | `current_ma` u16 | mA |
| 14 | `vin_mv` u16 | mV |
| 16 | `tip_mohm` u16 | mΩ |
| 18 | `ambient_c_x10` i16 | 0.1 °C |
| 20 | `mos_c_x10` i16 | 0.1 °C |
| 22 | `pid_p_x1000` i16 | ×1000 |
| 24 | `pid_i_x1000` i16 | ×1000 |
| 26 | `pid_d_x1000` i16 | ×1000 |
| 28 | `pid_band_x10` u16 | 0.1 |
| 30 | `pid_freq_hz` u16 | Hz |
| 32 | `state` u8 | Tool state |
| 33 | `error` u8 | `g_error_flags` |
| 34 | `tool` u8 | tip/tool model |
| 35 | `flags` u8 | reserved |

## Host tool

```bash
python3 tools/tc22_usb.py hello
python3 tools/tc22_usb.py info
python3 tools/tc22_usb.py snap
python3 tools/tc22_usb.py stream 10 --count 50 --csv run.csv
python3 tools/tc22_usb.py boot
```

`boot` requests the bootloader (BKP magic `0xEEEE` + reset) and is the same
recovery path as `sys+update;`. A normal USB insertion no longer resets the
app; to flash, power off, plug USB, power on.

## Limits and next layers

- Current firmware sends at most one 64-byte CDC packet per 1 ms; with the
  4 KB ring the practical sustained rate is ~64 KB/s. This is ample for 10–50 Hz
  snapshots and decimated scope data.
- For raw 10–20 kHz scope capture, add a high-rate producer and ISR-driven
  re-arming; the framing and 8 KB USBRAM region are already sized for it.
- PID and tip-ID commands should be added as reserved CMD IDs, with explicit
  bench-mode gating and a timeout. Do not persist settings unless the host
  sends `save`.
- The protocol is app-level; RDP level 1 still blocks SWD flash reads and the
  bootloader remains untouched.

## v1.33 experiment extension

The v1.33 capture firmware adds:

- temporary `CMD 0x30 SET_LOOP` (50–373 Hz, max 300 s, not persisted);
- `EXP_SAMPLE` (`0x8A`) with raw PID temperature, display temperature, cold
  junction, duty, power, loop frequency and PID gains;
- `CMD 0x31 MARK` / `MSG 0x0A` event markers;
- `SET_STREAM` mask bit 0 selects `EXP_SAMPLE`; mask 0 keeps the v1.32
  snapshot.

See [V133_BENCH_CHARACTERIZATION.md](V133_BENCH_CHARACTERIZATION.md) for bench characterization results.

## Future bandwidth path (recorded, not enabled)

The current ~64 KB/s is the 1 ms task poll, not the USB controller. If a future
feature needs more, these are the known steps, in order:

1. **Re-arm bulk IN from the USBD data-in ISR** instead of waiting for
   `usb_debug_poll()`. Advance the ring tail and load the next 64-byte chunk
   into a static staging buffer in the callback. This allows multiple bulk
   packets per 1 ms frame.
2. **Grow the TX ring** from 4 KB to 16–32 KB. The upper SRAM has ~48 KB free;
   expand `USBRAM` in `tc22_app.ld` and `.usb_bss`. 4 KB is only ~4 ms at
   1 MB/s.
3. **Keep the ISR short and measure CPU load.** 19 packets/frame at 1 MB/s is
   ~19k interrupts/s. Heater/ADC interrupts must stay above USB; consider
   moving USBD from priority 0xF0 to ~0x80 only after measurement.
4. **Optional PMA double-buffering** for EP1 IN (the PMA is 512 B; EP1 uses
   64 B). Useful above ~0.5 MB/s, not required for the first jump.
5. **Host-side tuning:** raw termios, large reads, binary/CSV output, no
   per-frame printing. Python is fine at a few hundred KB/s; use C for ~1 MB/s.
6. **Add throughput counters** to INFO/protocol stats to measure rather than
   estimate.

Effort: ~1–2 days for 256–512 KB/s; ~3–5 days for 0.8–1 MB/s. Above
~1.2 MB/s is not possible on the F303's full-speed USBD; that would require
different USB hardware. For v1.32 PID/tip-ID work (2–40 KB/s) the current link
is already sufficient, so this path is intentionally deferred.
