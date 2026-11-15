# TC22 v1.32 — USB debug channel plan

Status: **Phase 1 implemented; hardware bring-up found the PC13 boot/reset path and an open USBFS attach issue. See [V132_USB_BRINGUP_FINDINGS.md](V132_USB_BRINGUP_FINDINGS.md).**

> **Hardware correction (2026-11-15):** The F303RET6 is **GD32F30x HD**, so
> the device USB is the classic **USBD at `0x40005C00`, IRQ 20**, not USBFS.
> `USBFS` (`0x50000000`/IRQ 67) is CL-only. The USBFS plan below is retained
> for history; the implementation must use USBD.

Base: `v1.31` tag (`c42c6e8`), 369,152-byte image, emulator-verified and flashed.
Out of scope for v1.32: PID auto-tuning, new UI features, bootloader changes.

## 1. Goal

Add a USB debug channel in application mode so the station can stream
telemetry and accept diagnostics without a UART header, while preserving the
existing `GEEBOON-MSD` bootloader path for recovery. The channel should be
good enough to support future PID auto-tuning (measured temperature, power,
duty, setpoint, error state and commands).

## 2. What is already known

| Fact | Evidence |
|---|---|
| MCU is **GD32F303RET6** (Cortex-M4F, 512 KB flash, 64 KB SRAM) | board marking, 2026-11-15 |
| Bootloader lives at `0x08000000..0x0800BFFF` (48 KB), app at `0x0800C000` | `docs/memory_map_and_addresses.md` |
| Bootloader enumerates as USB MSD `0484:5722`, 512 KiB | `docs/flashing_on_linux.md`, `lsusb` |
| App clock is **120 MHz** (SysTick LOAD 119999) | stock boot in Unicorn |
| USBD peripheral base **`0x40005C00`**, IRQ **20** (vector 36), for GD32F303RET6 HD | GD32F30x header + board marking |
| USB clock prescaler: `RCU_CFG0_USBFSPSC` bits 22:23; `/2.5` = 48 MHz | GD32F10x `gd32f10x_rcu.h` |
| USBD clock enable: APB1 `USBEN` bit 23; reset `USBRST` bit 23 | GD32F30x RCU |
| App currently has **no USB code** (no USBFS base references, no CDC strings) | stock binary scan |
| App USART1 is PA9/PA10 at 115200 with the AT parser and DMA | `src/comm.c` |
| Existing bootloader triggers in the app: `sys+update;` writes BKP magic `0xEEEE`, resets; `sys+iapmenu;` writes `0x5555` | `src/comm.c:397-412` |
| App vector table is only 76 entries (`0x0800C000..0x0800C12F`); USBFS vector 83 is **not present** | `build/tc22_fw.bin`, nm |
| Vector entries 19/20 and 67+ are currently `UsageFault_Handler`/absent | vector dump |
| RAM after `.bss`: `0x20003B8C..0x20003F08` (892 B), of which the linker reserves 512 B for MSP; ~380 B static headroom | `.nm` |
| FreeRTOS heap: `0x20001E24`, 6,144 B; task stacks currently UI 512, main 512, key 128, comm 128 | `reconstruction/rtos128.c`, `src/main.c` |
| Flash headroom: `_etext=0x0803A8F4`, next asset `0x08040900` (≈24.6 KB) | `verify_build` |
| `.data` must stay **zero-sized**: the load image already ends exactly at the background asset (`0x08066200`) | linker/Makefile history |
| PA11/PA12 (USB D-/D+) are not configured by the app | pin scan |
| Plugging USB while the app runs does **not** enumerate anything; the app has no USB and does not auto-jump | observed after the v1.31 flash |

### Bootloader/recovery model (important)

- The bootloader runs on **every reset**, before the app. With USB present and
  AC off, the bootloader stays in MSD mode; that is the recovery path.
- The app does **not** detect USB and jump to the bootloader today. The only
  software entry is the existing AT command `sys+update;` (and `sys+iapmenu;`),
  which writes a backup-register magic and resets.
- Adding CDC does **not** remove the power-off recovery path: the bootloader is
  a separate 48 KB image and still runs first. If the app crashes while AC is
  on, a power cycle (with USB connected) is required; there is no watchdog.
- Plan: expose `sys+update;` over the USB CDC as the software handoff, and keep
  the hardware power-off path as the primary recovery. Do not change the
  bootloader or the BKP magic.

## 3. Constraints that shape the design

1. **Vector table.** USBFS IRQ 67 is vector 83; the app table ends at vector 75.
   Interrupt-driven USB requires either a relocated/extended vector table or
   polling. Polling needs no table change and is the lower-risk first step.
2. **RAM is tight.** ~380 B static after the MSP reserve. USB state + rings
   must fit there or use the 6 KB FreeRTOS heap for the task stack; endpoint
   packet memory lives in the dedicated USBFS PMA (512 B), not the 64 KB SRAM.
3. **No initialized `.data`.** The flash image is exactly full to the
   background asset; any `static` with a nonzero initializer breaks the link.
   USB state must be `.bss`; descriptors and constants may be `const`/`.rodata`.
4. **Heater timing is sacred.** USB work must not delay the control loop or
   heater ISRs. No blocking waits in the USB path; bounded work per poll/ISR.
5. **Bootloader coexistence.** The app CDC must use a different VID/PID than
   `0484:5722` and must not disturb the BKP magic or flash layout.

## 4. Architecture options

### Option A — polled USBFS CDC (recommended for v1.32)

- Initialize USBFS at `0x50000000`, `USBFSPSC=/2.5` (48 MHz), AHB USBFS clock,
  PA11/PA12 AF, reset the controller, build descriptors, attach.
- Service USBFS from Task_Comm (or a dedicated `vUsb` task) every 1 ms:
  process reset/SETUP/IN/OUT, no IRQ 67, no vector-table change.
- CDC ACM with EP0 control + 64-byte bulk IN/OUT. 64 B/frame at 1 ms is
  ~64 KB/s raw, enough for 10–20 Hz telemetry and commands.
- Pros: no VTOR/vector relocation, no test-harness vector changes, smallest
  risk to the existing firmware.
- Cons: 1 ms polling may occasionally NAK; enumeration/control transfers are
  retried by the host, so this is usually acceptable but must be measured.
  Throughput/latency is limited.
- This is the Phase 1 implementation; if enumeration or bulk stability is poor,
  switch to Option B.

### Option B — interrupt-driven with an extended vector table

- Add an 84-entry vector table (336 B) in the free flash padding at
  `0x08040000` (before the style asset at `0x08040900`), with entry 83 =
  `USBFS_IRQHandler`; set `VTOR=0x08040000` in `Clock_Init` (currently
  `0x0800C000`).
- Add `USBFS_IRQn=67` handling; keep the USB ISR short (move data to rings,
  no RTOS calls except FromISR).
- Pros: reliable enumeration, low latency, more throughput.
- Cons: changes VTOR, the linker script, `verify_build` (etext/section), the
  board simulator's vector delivery, and all reset/vector audits. More work and
  more regression risk.
- Use only if Option A proves unreliable on hardware or future throughput needs
  exceed polling.

### Option C — UART-only debug

- Not sufficient: the front USB port is the accessible connector; the UART
  pins are not exposed. Keep the UART path working, but it is not the v1.32
  deliverable.

## 5. Proposed USB debug protocol (v1.32 scope)

Keep the existing UART/AT path untouched. On the CDC port, expose a small,
line-oriented protocol that is easy to use from a host script:

- Banner on connect: `TC22 v1.32 USB debug`.
- Telemetry (default on, 10 Hz, rate-limited):
  `T,<ms>,<state>,<set>,<live>,<pwr_w>,<duty_permille>,<err>,<model>,<amb>,<mos>,<vin_mv>,<dtc>,<boost>`
- Commands:
  - `dbg on|off` — enable/disable telemetry
  - `dbg rate <1..50>` — telemetry rate
  - `dbg snap` — one snapshot
  - `dbg boot` — same path as `sys+update;` (BKP magic + reset)
  - `dbg help`
- Future (separate version, after v1.32): PID tuning/step commands. If added,
  gate them behind an explicit `dbg bench on` with a timeout and never persist
  changes unless `dbg save` is issued.
- Ring buffers with drop counters; never block the control loop. Binary framing
  is not needed for v1.32.

Host tool: `tools/tc22_usb.py` using pyserial, with `--log`, `--csv`, `--plot`
(optional), and command passthrough. Document `/dev/ttyACM*` permissions /
udev rule.

## 6. Memory and resource budget (to validate in Phase 1)

- Flash: CDC + descriptors + protocol ≈ 4–6 KB; ~24.6 KB free. Extended vector
  table (Option B) adds 336 B.
- Static RAM: target ≤350 B for USB state + CDC rings (e.g., 64 B RX ring,
  128 B TX ring, 64 B state). If it does not fit, use the 120 B unused gap
  `0x20003B08..0x20003B80` or allocate rings from the FreeRTOS heap once.
- USB PMA: 512 B dedicated; EP0 64 B, bulk IN 64 B, bulk OUT 64 B, rest free.
- Task stack: raise `vUsb`/`vComm` from 128 B to 256–384 B from the 6 KB heap.
  Do not run the USB stack on 128 B.
- No new `.data`. Add a link-time assertion that `.data` remains 0.

## 7. Phases and acceptance

### Phase 0 — Confirm the hardware facts (0.5 day)

- MCU confirmed **GD32F303RET6 HD**: USBD at `0x40005C00`, IRQ 20, PA11/PA12.
  USBFS is CL-only. Port the F30x USBD library.
- If a SWD probe is available, dump the 48 KB bootloader and disassemble its USB
  init/descriptors to confirm clock, PMA layout and attach behavior. Otherwise
  use the GD32F10x/F30x USBFS library/reference manual.
- Confirm whether the board has VBUS sensing; if not, attach unconditionally and
  detect the host by USB reset/SOF.
- Acceptance: written register/clock/PMA note; no code.

### Phase 1 — USBFS enumeration (1–2 days)

- Clock/reset/pin init, descriptors, EP0 control, SETUP handling.
- Enumerate as CDC ACM (or a temporary simple device first) on Linux; `lsusb`
  and `/dev/ttyACM0`.
- Dry-run image first; heater disabled, tip out.
- Acceptance: stable enumeration and re-enumeration after unplug/replug.

### Phase 2 — CDC data path + host tool (1–2 days)

- Bulk IN/OUT, rings, line coding, echo test, host script.
- Acceptance: 30-minute echo/log soak with no disconnects or lost control-loop
  timing; `make status`/heater timing unchanged.

### Phase 3 — Debug protocol + telemetry (1–2 days)

- Snapshot formatting, 10–20 Hz telemetry, `dbg` commands, drop counters.
- Host CSV logging and basic plot.
- Acceptance: 30-minute telemetry log at 20 Hz with no missed control deadlines;
  values match the UI/graph.

### Phase 4 — Bootloader handoff and recovery (1 day)

- `dbg boot` maps to `BKP_WriteBootFlag(0xEEEE)` + reset; verify the bootloader
  enumerates as `0484:5722`.
- Verify power-off + USB recovery with the app deliberately not running.
- Acceptance: flash a test image over USB after `dbg boot`; recover with a
  power cycle if the app is halted/crashed.

### Phase 5 — Verification and release (1–2 days)

- Host unit tests: descriptors, string encoding, ring wrap, command parser.
- Unicorn MMIO test for the USBFS init sequence (mock registers) and RAM/flash
  budget checks.
- Full `make verify` updates for any vector/VTOR/RAM changes.
- Hardware bench checklist, docs, tag v1.32.

Estimated total: **~6–9 working days**, dominated by hardware iteration.

## 8. Tests to add

- `tests/test_usb_protocol.py`: descriptor lengths/checksums, string descriptors,
  CDC line coding, ring wrap/drop, command parser, telemetry format.
- `tests/test_usb_regs.py`: expected USBFS/RCU init writes and reset sequence
  using a register stub (no real USB host).
- `tests/test_v132_ui.py` or extend `test_v131_ui.py`: no regressions in the
  existing UI/menu; bootloader command does not alter settings besides the
  intended BKP magic.
- Hardware: enumeration, unplug/replug, 30-minute soak, telemetry accuracy,
  `dbg boot`, power-off recovery, and a normal-image heater run with a tip
  after USB tests (explicit authorization).

## 9. Risks and mitigations

| Risk | Mitigation |
|---|---|
| USBFS base/IRQ/clock assumption wrong | Phase 0 dump/disassembly; dry-run bring-up; no heater |
| IRQ 67 cannot fit the stock vector table | Option A polling first; Option B extended table in free flash |
| RAM exhaustion | Budget above; heap for task stack; trim rings; no `.data` |
| USB stack blocks control loop | Bounded polling/ISR, rings, no waits; test heater timing |
| Host driver issues (Windows) | CDC ACM with a known VID/PID; document Linux udev; test Windows if required |
| Bootloader handoff breaks recovery | Keep power-off USB path; do not change bootloader/BKP; `dbg boot` uses existing magic |
| App crashes while USB attached | Power-cycle with USB connected enters bootloader; document; consider a watchdog later |
| CDC PID collides with bootloader | Use a different VID/PID (e.g. `0x1209:0x0001` for development) |

## 10. Decisions (approved 2026-11-14)

1. **CDC ACM.** Serial port; Linux `cdc_acm` driver, no custom host driver.
2. **Polled USBFS first.** 1 ms service; move to the extended vector table only
   if enumeration/throughput measurements require it.
3. **VID/PID:** `0x1209:0x0001` (pid.codes) for development.
4. **v1.32 scope:** read-only telemetry + `dbg boot` + `dbg help`. **PID tuning
   is explicitly out of scope for v1.32.**
5. **Bootloader dump:** not available without SWD disassembly, and the USB MSD
   interface exposes only the virtual FAT (`READY.TXT`), not flash. **Do not
   touch the bootloader.** Proceed from the GD32F10x USBFS library/reference;
   the power-off USB recovery path remains independent.
6. **Host OS:** Linux only (`/dev/ttyACM*`).

### Bootloader question

There is no documented USB flash-read path in the bootloader: it enumerates as a
mass-storage device with a virtual FAT and does not expose raw flash. The `0x5555`
`iapmenu` magic used by the app is undocumented and must not be treated as a
read primitive. Without SWD, the bootloader stays untouched; Phase 0 uses the
GD32 USBFS reference instead.

### Immediate next step

Implement the USBFS DWC2 device transport (clock/reset/PA11-PA12/descriptors/
polled `usbd_isr`) on the `feat/v132` branch, using the GD32F10x
`Firmware/GD32F10x_usbfs_library` (DWC2 register model) as the reference. The
first build will be tested with the **heater-disabled dry-run image**; hardware
flashing will be requested separately. The host-side protocol tool and protocol
unit tests can be developed in parallel without hardware.

## 11. Open questions

- USBD attach/clock/IRQ 20 after the PC13 bypass; USBFS is not the core.
- Whether the USBFS PHY/D+ pull-up needs VBUS, or the attach sequence is
  failing for a clock/`GCCFG`/`usbd_connect` reason; SWD required.
- Whether the bootloader's `0xEEEE` magic is checked on every reset or only on
  power-on; test on hardware.
- Whether the app's 120 MHz clock can be kept while USB runs at 48 MHz (`/2.5`)
  without affecting TIM/ADC timing (it should not, but verify).
- Whether USBFS PMA layout in the GD32 library matches this package.
- Whether the front USB-C data lines are exclusively the MCU USB (expected,
  because the bootloader enumerates) or shared with a UART bridge.
