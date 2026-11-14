# Recreating the stock v1.28 binary from source

Updated 2026-11-14. This is the active project objective; historical UI patches
and the earlier emulator verification queue are separate work.

## Acceptance target

Recover the C/assembly source, data, runtime, startup and build configuration
needed to reproduce the original binary exactly where possible. Where identical
bytes cannot yet be produced, record the specific difference and its reason.
Matching visible UI behavior or a small set of function outputs is insufficient.
For project purposes, this `v1.28` C source reconstruction is tagged at `v1.28`
as the completed parity baseline after both full emulator parity checks and
user-authorized physical TC22 + T245 tip testing matched stock behavior, while
preserving the compiler/toolchain and untested-cartridge caveats below.

Reference: `firmware/stock/TC24_TC22_1.28_20260509.bin`, 369,152 bytes loaded at
`0x0800C000`, SHA-256:

```
d32587afc1933f8d40611ce8b76ea0dbeda20cd246104a4bfae17553427e6b15
```

`reference/v128.json` pins that identity and **444 bounded runtime/clock/startup/control/driver/UI/library
instruction ranges** across `0x08028B68..0x08039BF8`, validated by
`tools/stock_reference.py --output-dir build/reconstruction` (`390`
`reconstructed_and_verified`, `51` `disassembled_stock_helper`, `2`
R9-parameterized scatter reference routines, `1` non-returning fault handler).
Names describe recovered behavior; they are not original debug symbols.

## Current implementations

- `reconstruction/rtos128.c` and `rtos128_port.S` replace the former custom
  scheduler in both application images. They implement the stock heap, lists,
  task scheduler, idle cleanup, tick wrapper and Cortex-M exception port.
- `reconstruction/startup128.c` supplies instruction-derived SystemInit and
  HardFault behavior. HardFault requests reset through AIRCR, as stock does.
- Initial MSP now matches stock (`0x20003F08`). The linker checks that at least
  512 bytes remain above the reconstructed application's additional globals;
  this is not a worst-case physical stack-usage proof.
- `reconstruction/clock128.c` supplies the integrated RCC/FLASH clock sequence
  and frequency calculation. Ordered read/write differential tests pass.
- `reconstruction/preset128.c` supplies preset selection. Invented fallback
  temperature/calibration repairs were removed from the parity application.
- `reconstruction/reset128_entry.S` supplies `Reset_Handler` (`r128_reset_entry`),
  calling `SystemInit` then `r128_application_runtime()` in `src/startup.c`.
- Reset/SRAM startup now runs `Data_InitNamedSram()` (`src/sram_data.c`)
  instead of linking `src/stock_scatter.bin` or executing the stock runtime
  scatter decompressor. Named C structures, lookup tables (NTC LUT, tip
  profiles, PID defaults, RCC prescaler shift table), and zero-fill ranges
  populate `0x20000000..0x20001E21` and `0x20001E24..0x20003B07` while
  preserving the untouched 2-byte hole at `0x20001E22..0x20001E23`. C
  `.data`/`.bss` initialization and `reconstruction/data128.c`
  (`r128_relocate_data()`) follow before `main()`. `src/stock_sram_init.bin`
  and `reconstruction/scatter128.c` are retained only as unlinked
  test/reference fixtures and are no longer linked into application images.
- Flash asset partitions (`0x0800C130..0x08028B67`, `0x08040900..0x080661FF`)
  are supplied by named C tables in `src/rom_assets.h`, `src/rom_assets_icons.c`,
  `src/rom_assets_gbk.c`, `src/rom_assets_fonts.c`, `src/style_assets.c`, and
  `src/bg_image_assets.c` rather than raw `.bin`/`.S` embeds.
- `reconstruction/heater_irq128.c`, `temperature128.c`, `tip_gate128.c` and
  `control128.c` are linked into both application images (`TIM0_UP_IRQHandler`,
  `TIM0_CC_IRQHandler`, `r128_temperature_combine` called from `ADC_SampleSwitch`,
  `r128_tip_sample_ready`, and `Thermocouple_And_PID_Step`).
- Recent parity fixes in `src/adc_power.c` (`ADC_ProcessDmaWindow` `scaled_duty`
  divisor `100` -> `1000` matching `0x08031B96..0x08031BA0`), `src/pid.c` (six
  instruction-verified fixes across `PID_Compute` at `0x0802E966` and
  `PID_UpdateFromPreset` at `0x0802EF42`, including `p->kd` derivative Kahan
  summation, `one_minus_ramp` clamping, `band_mode` hysteresis, `prev_max_out`
  limiting, and the `!(clamped | rst)` anti-windup `else` branch), and
  `src/thermocouple.c` `Heater_CalcPowerAndLimit` divide constants pass
  isolated differential tests and full `make verify`.
- `Heater_CalcPowerAndLimit` at `0x0802B476` uses **two different** stock
  divisors: `/1,000,000` at `0x0802B4B4..0x0802B4BA` (magic `0x431BDE83`,
  `asr #18`) and `/1,000` at `0x0802B4C0..0x0802B4C4` and
  `0x0802B530..0x0802B536` (magic `0x10624DD3`, `asr #6`). The reconstruction
  previously used `/1000` and `/100`; that made the recomputed power limit ten
  times too small for a non-zero denominator (e.g. stock `950`, old C `50`)
  and ten times too large when the denominator was zero. The differential
  fixture now writes the addresses stock actually reads (`0x20000E02`,
  `0x20000E00`, `0x20000DFC`, `0x200015D4`) and runs under the Cortex-M3
  (`mclass=True`) profile so its `SMULBB`/`UDIV` path executes.
- `src/adc_power.c` ADC telemetry was audited and corrected on 2026-11-13.
  `hist_eff_pow` is computed from limit, duty and current in the exact stock
  truncation order at `0x08031C22..0x08031C56`, not from `v_mv`. Stock's
  `Filter_U16` (`0x08032740`) returns the sum and does not write a global; the
  caller stores `sum/10` (magic `0xCCCCCCCD >> 3`) in `eff_pow_w` at
  `0x08031D72..0x08031D7E`. `hist_eff_pow[5]` is stored at `+0x834`
  (`0x20000E04`), while `eff_pow_w` at `+0x83E` receives the filtered value.
  `ADC_ConvertCurrentMa` and `ADC_CalcRmsPower` use `UMLAL` with the conversion
  magic preloaded (`0x0803195C`, `0x08031970`, `0x08031980`, and
  `0x08031E9A..0x08031EBE`), so the 64-bit product has a `+magic` term before
  the shift. The omitted term changed some converted currents by one count and
  kept `rms_pow_w` at a warm-up average in the earlier build.
- `src/adc_cal.c` sensor/init audit (2026-11-13): the filter rings and index
  are now at the stock fixed addresses `0x2000372C` (ch1), `0x20003738` (ch3),
  `0x20003744` (ch7), `0x20003750` (ch5) and `0x2000375C` (`filt_idx`), not in
  linker `.bss`. NTC results below `-190` are clamped to `250` as stock does at
  `0x080302B8..C4` and `0x080302EA..F2`. Vbus conversion uses the signed
  `SMULL` magic `0x80080081` (`0x08030316..0x08030320`), not a `/4088`
  substitute. ADC GPIO/DMA/ADC2/Calibrate initialization produces the same
  ordered MMIO sequences as stock (2/12/21/30 writes).
- `src/hal_drivers.c` helper audit (2026-11-13): `DMA_DeInit` now also
  read-modify-writes the matching DMA1/DMA2 IFCR four-bit field as stock does at
  `0x08032950..0x08032A2A`; the earlier version cleared only CCR/CNDTR/CPAR/CMAR.
  ADC init/command/channel helpers, DMA init/command/deinit/counter helpers and
  GPIO_Init match stock register effects in a direct differential fixture.
- `TIM0_Init`/`TIM_DeInit` were corrected on 2026-11-14 to match the stock
  heater initialization: PB1 is driven high with `GPIO_WriteBit`; the
  `0x080320E8` helper is a DBGMCU_CR read-modify-write (two `0x1000` calls), not
  PB15; TIM3 OC1 uses `oc_npolarity=8`; `g_tim0_arr` is set before the TIM1
  APB2 clock; `TIM_Cmd(TIM0,0)` precedes `TIM_DeInit`; `TIM_DeInit` toggles the
  matching RCC reset bit instead of writing timer registers; OC3/OC4 preload is
  disabled; and the invented final `TIM_CtrlPWMOutputs`/`TIM_SetCCR4` writes are
  removed. The full 48-write sequence matches stock.
- USART/EXTI audit (2026-11-14): stock `0x08036E18` is `USART_ClearFlag`
  (writes `~flag` to SR), not a read-back getter; `UART_CheckRxIdle` now clears
  the idle flag. `USART_Init` uses the caller's baud value directly (stock's
  divide-by-zero path gives BRR 0) instead of an invented 115200 fallback.
  `EXTI_ConfigEncoder` uses NVIC preemption priority 0, matching stock.
  USART init/command/clear/DeInit, EXTI encoder and all 256 RCC flag encodings
  pass direct differential tests.
- `Settings_ResetDefaults` (`0x080322B8`) no longer copies a 304-byte guessed
  table. Stock writes 250 bytes as constants, leaves 68 bytes untouched, and
  performs 6 partial-bit updates; the previous table clobbered preserved
  calibration bytes (for example `+0x43`, `+0x4C..0x4F`, `+0x62..0x63`,
  `+0x79..0x87`, `+0x126..`) and four bitfields. The reconstruction now matches
  stock on 23 zero/dirty/random initial patterns; this is runtime-behavior
  equivalence, not proof of the original source ordering.
- Full application module audit & differential expansion (2026-11-14):
  - `src/flash_cfg.c`: `Settings_ResetDefaults` (`0x080322B8`) writes only the 250 constant bytes, preserves the 68 calibration/hardware bytes untouched, and performs the 6 partial-bit RMW updates (`+0x46, +0x7E, +0xB6, +0xEE, +0x126` `& 0x07 | 0x18`; `+0x12D` `& 0xFC | 0x02`). `Flash_WaitForLastOperation` (`0x080330EC`) implements `Flash_GetStatus()` returning `1..5` (`BSY`, `PGERR`, `WRPRTERR`, `COMPLETE`, `TIMEOUT`). `Flash_ProgramHalfWord` (`0x08032FA2`) uses timeout `0x0000FFFFU`. `Flash_EraseOptionBytes` (`0x08032F2A`), `Flash_PrefetchBufferCmd` (`0x08032EBC`, two-step `FLASH_ACR` clear/set), `PWR_BackupAccessCmd` (`0x08032E5C`), and `BKP_TamperPinCmd` (`0x08032EA0`) match stock MMIO sequences.
  - `src/thermocouple.c` & `src/tool_state.c`: `Tip_SampleResistance` (`0x0802F65E`) uses the stock polarity condition `(g_hw_ver_raw < 0x0136U && g_tip_pol_pin != 0U) || (g_hw_ver_raw >= 0x0136U && g_tip_pol_pin == 0U)`. `Tip_DetectModel` (`0x0802F6C4`) guards the non-stock manual-tip override under `#ifdef TC22_DRY_RUN_HEATER_DISABLED`. `ADC_ResetTcFilter` (`0x0802E8A4`) zeroes `+0x0B` and `+0x0D` and preserves `+0xA4, +0xA8, +0xAC`. `Tool_DetectInit` (`0x0802F5A0`) removes 15 redundant threshold writes already populated by scatter-load.
  - `src/comm.c`, `src/heater_pwm.c`, `src/hal_drivers.c`, `src/adc_cal.c`, `src/input.c`: `UART_Init` (`0x080369B0`) passes `0x0021U` to `RCC_APB2PeriphClockCmd` and passes `baud` verbatim. `UART_CheckRxIdle` (`0x080369F0`) uses `g_uart_rx_last_tick < (g_ui_tick_cnt - 5U)`. `Comm_HandleFrame` (`0x08036E20`) avoids writing `tok[tok_len]` when `tok_len >= 300U`. `Encoder_Init` (`0x0802C800`) and `Tool_SensorGpioInit` (`0x0802F900`, `GPIO_SetBits` on PB0) match stock MMIO write sequences 1-for-1. `USART_Init` (`0x08036D30`) supports `OVER8`, `USART_DeInit` (`0x08036CA0`) covers `USART1..UART5`, and `USART_Cmd` (`0x08036DF0`) clears `UE` with `0xDFFFU`. `Heater_EmergencyOff` (`0x0802E390`) calls `GPIO_WriteBit` in the normal parity build.
  - `src/ui_graph.c`, `src/lcd.c`, `src/main.c`, `src/adc_power.c`: `UI_Theme1Draw` (`0x08029B80`) restores the `"TMP"`/`"MOD"` label redraw when `g_settings_base[0x12D] & 1` is set; `LCD_DrawChar_Clipped` (`0x0802A4B0`) checks `cy <= y_end` in the 1bpp loop; `Task_InputAndFan` (`0x08036390`) removes the non-stock `Input_Init()` call; `DMA_ADC_IRQHandler` (`0x08032040`) writes `*adc3_sr = ~0x0001U` directly.
- `reconstruction/scatter128.c` is integrated into reset. Its two algorithms
  match stock on dirty SRAM, relative destinations, zero-fill tails,
  literal/overlap runs, extended lengths and distances; the linked records and
  compressed asset are audited by `tests/verify_build.py`, and
  `tests/test_reset_images.py` runs the real reset on dirty RAM.
- Original compiler/linker/FreeRTOS provenance,
  substituted formatting (`src/rtos_libc.c` custom `sprintf`/mem helpers) and
  newlib-nano soft-float runtime, raw `src/stock_assets.bin` (`117,304` B),
  raw `src/stock_sram_init.bin` (`7,716` B), remaining `src/` module audits, and
  trailing asset packaging remain incomplete. The application is **not
  byte-identical** or ready for hardware flashing.

## Findings established from the binary

| Finding | Instruction/literal evidence | Consequence |
| --- | --- | --- |
| Requested task priorities above 4 become 4 | `0x08030AD8..0x08030AE2` | Requested priorities 5 and 6 are peers in stock. The recovered scheduler now clamps these priorities; the removed scheduler did not. |
| Five ready lists, bitmap selection and round-robin index advancement | `0x08030B3C..0x08030B60`, `0x08030EB4..0x08030EF8` | Reconstruct list-based scheduling, including equal-priority behavior. |
| TCB is 76 bytes; task names have 16-byte storage with final byte forced NUL | `0x08030A86`, `0x08030AA8..0x08030AD4` | Preserve allocation/layout and name behavior. |
| Heap storage is 6,144 bytes; this layout initially exposes 6,128 free bytes including block headers | `0x08032BE4..0x08032C38`, heap base literal at `0x08032D94` | Stock allocates stacks and TCBs dynamically; The removed custom scheduler used fixed stacks. |
| Critical nesting is at `0x20001718`, initialized to `0xAAAAAAAA`; the port writes BASEPRI=`0x0B` | `0x080308A6..0x080308CC`, literal `0x08030900`, stock Reset-to-main SRAM | Preserve observed behavior. Effective physical interrupt masking requires a separate MCU priority-bit audit; do not silently substitute a conventional mask. |
| Tick setup writes CTRL=0, VAL=0, LOAD=119999, CTRL=7, in that order | `0x08030908..0x08030918`, literal `0x08030920` | Establishes 120,000 source-clock cycles per tick. A 1 ms period depends on a 120 MHz source. The old 108 MHz startup comment was not evidence. |
| Clock setup passes PLL field `0x08340000` | `0x08036ADE..0x08036AE2`, literal `0x08036B64` | Retain the exact field and audit clock helper behavior; do not infer a bootloader clock from a comment. |
| Stock SystemInit resets RCC and sets VTOR=`0x08000000`; later Clock_Init sets application VTOR | `0x08037988..0x080379C6`, `0x08036B0C..0x08036B14` | SystemInit is recovered; scatter/zero initialization is now integrated. Original linker/data layout and named source data remain incomplete. |

Corrected historical runtime labels:

| Actual entry | Meaning | Previous incorrect label/location |
| --- | --- | --- |
| `0x080308A6`, `0x080308BE` | Enter/exit critical section | `0x080308EA` is inside the tick handler |
| `0x080308CE` | RTOS tick handler | Previously assigned to `0x08032BE4` |
| `0x08032BA2` | SVC handler | `0x08032B90` is inside PendSV |
| `0x08032BE4` | Allocate from heap | Previously labeled RTOS tick |
| `0x08032CE8` | Free heap block | Previously labeled allocation |
| `0x08032D2E` | Insert/coalesce a free block | Previously labeled heap initialization |
| `0x08037A04` | Vector SysTick wrapper: UI tick then RTOS tick | Distinct from `0x080308CE` |

## Recovered source and verification

The runtime covers the 17 original returning primitive entry points plus idle,
scheduler startup, SVC/PendSV, first-task launch and vector SysTick. Differential
fixtures compare full SRAM outside invocation scratch stacks, masks, defined
returns and ordered MMIO writes. Only explicitly checked function-pointer
relocations are normalized. No C dependency calls back into stock helpers.

`tests/test_stock_rtos_primitives.py` has 15 tests covering list/heap sequences,
all 31 ready-priority combinations, priority clamping, five task allocations,
failures, task delay, pending-ready/ticks and rollover. The six port tests execute
handler instructions through SVC/EXC_RETURN events, including task register
save/restore and idle cleanup. Actual hardware frame stacking is modeled by the
separate full-system harness; it is not physical exception validation.

Two startup tests cover 202 RCC reset seeds and eight AIRCR priority groups.
Three clock tests cover register helpers, 628 frequency configurations and nine
complete clock-start fixtures, comparing ordered MMIO reads and writes as well
as SRAM. They preserve separate reset/configuration writes, HSI/PLL bit-band
stores, stock FLASH masks and the final SysTick priority write. Oscillator lock
and physical timing are modeled, not measured.

The scatter loader is integrated in `reconstruction/scatter128.c` and called by
reset. Stock expands 1,635 compressed bytes at `0x08038198` into **7,714 bytes**,
ending at `0x20001E22`. The next two bytes are untouched. Zero initialization
covers `0x20001E24..0x20003B07`; bytes above that range are also untouched by
this loader. The linked compressed stream is `src/stock_scatter.bin`
(SHA-256 `d4b22ee7…921f65`), regenerated by `tools/scatter_reference.py`; a test
asserts the linked copy equals the stock slice. The earlier 7,716-byte SRAM
import included two zeros from the emulator's initial RAM state and had the 260
function/string pointer words scrubbed. Those words now arrive with stock values
from the decompressor and are then replaced by `r128_relocate_data()`. Named
table/source reconstruction is still pending; a raw compressed embed is not
source parity.

The preset selector at `0x0802EFE4` is recovered and passes 3,072 model/saved-model
combinations. Stock does not synthesize default temperatures or calibration when
selecting the no-tool fallback. The earlier C's 350 C default repair was a
behavioral substitution and has been removed from the parity build. The normal
empty-handle fixture now agrees with stock: pointer `0x200015E8`, setpoint word 0.
This describes stock software state; it is not a suggested physical setpoint.

The task-return error loop is translated but not dynamically verified. Provenance
leads (2026-11-13): stock reset jumps to a `__main`-style stub at `0x08037F54`
that calls the scatter dispatch at `0x08037A94`; the record format matches the
ARM Compiler 5 runtime scatter-loading scheme
([ARM runtime documentation](https://documentation-service.arm.com/static/641d6ff4ac798355e7426c4c)).
The 76-byte TCB with 16-byte task names matches FreeRTOS **V8.2.3** with
`configUSE_MUTEXES=1` (V9 with task notifications disabled also yields 76 bytes),
consistent with five ready priorities. These identify families, not exact
releases: the original compiler/linker version and FreeRTOS configuration
remain unproven. The reconstruction is built with GCC 9.2.1
(GNU Arm Embedded 9-2019-q4-major). The Makefile defaults to
`tools/toolchain/gcc-arm-none-eabi-9-2019-q4-major/bin`; set `TOOLCHAIN=...`
for another installation. Source comparison:
[FreeRTOS V8.2.3 tasks.c](https://github.com/FreeRTOS/FreeRTOS/blob/V8.2.3/FreeRTOS/Source/tasks.c).

### Reproduce

```bash
# Unicorn 2.1.3 has a cp312 wheel; use Python 3.12.
python3.12 -m venv .venv
.venv/bin/python -m pip install -r reconstruction/requirements.txt
make verify-reconstruction
make verify
```

Make uses `.venv/bin/python` when present; `PYTHON=...` can override it. All tests
are offline. `make verify-reconstruction` verifies stock identity, emits bounded
disassembly/inventory, checks compilation and runs all unit tests across 12
runtime/startup/clock/scatter/preset/SysTick/encoding/control suites.
`make verify` additionally builds both applications, runs full-image byte
accounting (`tools/image_diff.py`), layout/reset/relocation checks, differential
functions, isolated sensor/UI tests, the full-system suite and 45-case pixel
comparisons.

The historical `test_e2e_unicorn.py` is an **isolated sensor/UI fixture**: it stops
boot at first-task launch, initializes task bodies separately and runs ADC/PID/UI
calls. It now rejects instruction-budget exhaustion and checks actual returns.
Because its synthetic ADC values do not describe a real hot tip, it seeds a known
C245-class detection result and checks ambient pipeline temperature; integrated
tip insertion and >100 C response are covered by full-system test 04. It does not
validate integrated scheduling; the full-system suite does that.

### Confirmed emulator regression

`tests/emulator_guard.py` is a 12-byte, firmware-independent reproducer:

```text
1000: movs r2,#7; bx lr
1004: cmp r0,#0; it ls; strls r0,[r5]; b 0x1000
```

With a `UC_HOOK_MEM_WRITE` callback installed, Unicorn 2.1.4 skips the `movs` at
the branch target when the conditional store is false after an earlier true run.
R2 remains zero instead of seven. Unicorn 2.1.3 passes the same instructions and
hook. This was the cause of observed task-count corruption (6 instead of 5),
creation-count corruption (4 instead of 5) and stalled scheduling in 2.1.4.
The internal engine defect has not been traced to a specific upstream commit.

Invalidating translated blocks between isolated calls happened to avoid the
original fixture failure, but was insufficient for whole-firmware execution.
The repository now pins 2.1.3 in a local virtual environment and runs the tiny
execution check before firmware tests. No firmware bytes or expected outputs
were changed to accommodate the emulator. Earlier 2.1.4 test claims must be
rechecked under the guarded environment.

### Initialized-data relocation audit

`reference/v128-data-relocations.json` names all 152 function-pointer words and
records all 108 string-pointer words scrubbed by the old import. Existing source
address annotations and explicit wrapper relationships provide the function-name
mapping; it does not establish equivalence of every function body.

`tests/test_data_relocations.py` executes `r128_relocate_data` against the real
linked application menu constructor. It checks every function pointer by name,
every string byte including NUL, then compares all 7,714 initialized bytes
after normalizing those explicitly verified relocations. Both normal and dry-run
images pass. Two theme callbacks previously remained zero until UI initialization;
`r128_relocate_data` sets them as part of the complete table audit and is now
called by `r128_application_runtime()` in `src/startup.c` before `main()`.
Initial pre-relocation SRAM now comes from the stock scatter decompressor;
`r128_relocate_data()` replaces the 260 stock pointer words. Named C definitions
for the data tables and strings remain pending.

### Exact-byte components

`tests/test_exact_encoding.py` links recovered assembly at stock addresses and
compares complete regions, with no copied instruction blob:

- Exception port at `0x08032B5C..0x08032BE3`: **136/136 identical bytes**, including
  PendSV, SVC, first-task launch, padding and two literal words.
- Reset entry at `0x08037D1C..0x08037D2B`: **16/16 identical bytes**, including the
  SystemInit/runtime target literals.

External symbol addresses are fixed to stock only for these standalone artifacts.
The application's relocated port and C reset are not claimed byte-identical.
Generated evidence is `build/reconstruction/exact-{port,reset}.{elf,bin}`.

### Integrated verification status

Verified on the final build (2026-11-13) under Unicorn 2.1.3. The stages below
were run as separate commands, so there is no single `make verify` exit code;
each listed stage completed with exit code 0 on the final image hashes.

- Both normal (`build/tc22_fw.bin`) and dry-run (`build/tc22_fw_dryrun.bin`) builds
  and `make syntax-check` compile without errors or warnings under GCC 9.2.1
  (the `startup128.c` noreturn-alias warning was fixed; image hashes unchanged).
- `make verify-reconstruction` passes all unit tests across 12 suites plus
  stock SHA-256 verification, 50-routine bounded disassembly (`3,196` bytes),
  scatter inventory, `emulator_guard.py`, and `rtos128.c` syntax check.
- `tests/verify_build.py`, `tests/test_reset_images.py` (normal/dry-run dirty-RAM
  reset), and `tests/test_data_relocations.py` (all 7,714 initialized bytes) pass;
  `verify_build` checks the linked scatter records and compressed asset.
- `tests/test_differential.py` passes all **19** differential suites, including the
  audited `src/adc_power.c`, `src/adc_cal.c`, `src/hal_drivers.c`,
  `src/heater_pwm.c`, `src/comm.c`, `src/flash_cfg.c`, `src/input.c`,
  `src/tool_state.c`, `src/pid.c` and `src/thermocouple.c` paths.
  Fixtures cover 31 DMA-window, 26 average, 20 current-conversion, 6
  filter, 24 RMS-rounding, 12 multi-call sensor-filter, 96 stand/tilt, 4
  ADC-init-sequence, 33 ADC/DMA/GPIO and 30 TIM helper-body cases, 48
  TIM0-init writes, 4 USART-init + 4 command/clear/DeInit, EXTI encoder, 256 RCC
  flag encodings, 24 settings-reset dirty-RAM patterns, 32 buzzer cases, 268
  `Tool_StateMachine` scenarios, all 8 thermocouple/power/sample subroutines,
  tip resistance/model detection, `UART_Init`/`Hardware_PostInit`/`Comm_HandleFrame`,
  `Input_PollKeys`/`Encoder_Init`/`Tool_SensorGpioInit`, and all Flash/OptionByte/BKP
  persistence helpers.
- `tests/test_e2e_unicorn.py` passes (isolated ambient sensor/UI pipeline;
  full-system test 04 owns hot-tip insertion).
- `tests/test_full_system_diff.py` passes **8/8** tests in `595.8 s`: the
  original seven plus `NormalBuildControlParityTests.test_01_active_closed_loop_power_parity`.
- `tests/verify_screens_parity.py` passes **45/45** screen/key cases with zero
  pixel differences on the final build.

The first runtime-only system rerun passed 6/7. Its remaining menu-roundtrip test
was sending keys before redraw completion and assuming About had opened without
checking it. Stock reproduced the same incorrect sequence. The corrected test
checks each selection, dialog item, callback and return transition in both VMs.
It uses the virgin settings' encoder reversal bit and waits for completed draws.
The old empty-handle SET>=150 assertion also contradicted stock and has been
replaced with explicit stock pointer/value checks.

Clock integration exposed a separate harness timing error: it injected SysTick at
the end of the same virtual millisecond in which the timer was enabled. The model
now waits for the next interval after enable/VAL clear; a regression test checks
that neither operation injects an immediate exception. The timer still uses a
coarse 1 ms model, not cycle-accurate timing or general reload/frequency modeling.
SysTick reload-on-next-clock behavior is described by the
[TI Cortex-M3 driver reference](https://software-dl.ti.com/dsps/dsps_public_sw/sdo_sb/targetcontent/mcusdk/2_15_00_17/exports/tirtos_full_2_15_00_16374/doc/driverlib/group__systick__api.html).

Current artifacts (verified 2026-11-14):

| Build | Bytes | End exclusive | Reset vector | SHA-256 |
| --- | ---: | --- | --- | --- |
| Normal (`build/tc22_fw.bin`) | 369152 | `0x08066200` | `0x080367E5` | `f4b0520383b5a4bdf4c62d05d91bba26f1e29cbca14b1c5d0589a7d7b0986206` |
| Dry-run (`build/tc22_fw_dryrun.bin`) | 369152 | `0x08066200` | `0x0803679D` | `c6b338790d0b20d730ae62631734967b18e286e95dd6fc0cad7d594aa96b3d33` |

Both use initial MSP `0x20003F08`, additional `.data` and `.bss` size 0 after moving the ADC filter rings to fixed stock addresses.
Both now emit the complete **369,152-byte** image and link the stock trailing
partitions at their fixed addresses: style/color `0x08040900` (256 B) and the
`153,600`-byte background `0x08040A00..0x080661FF`. `tests/verify_build.py`
compares both partitions against stock. `src/style_assets.c` now defines
`g_stock_style_colors[128]` in `.style_assets` at `0x08040900..0x080409FF`
(replacing `.incbin "src/stock_style.bin"` with 100% byte-identical output), while
`src/stock_picbin.bin` is still a raw stock asset pending named source recovery.
Stock's region between the stock code end (`0x08039BF8`) and `0x08040900` is
zero padding; the reconstructed `_etext` now ends at `0x0803A23C` and matches
the padding from there onward. The image is **complete in
length and layout but not byte-identical**: 300,030 of 369,152 bytes (81.28%)
match stock. The stock font/bitmap asset block, padding, style colors and
background image are exact; the reconstructed code/rodata region
(`0x08028B68..0x0803A23C`) matches only 2,468 of 71,380 bytes, and the vector
table 100 of 304. This is packaging, not source or heater-safety parity.

## Known active gaps & handoff notes for next agent

- **Always run Unicorn tests via `.venv/bin/python` (Unicorn 2.1.3)** and call
  `require_correct_thumb_execution()` from `tests/emulator_guard.py` in any new
  Unicorn scripts. When running `make verify`, note `test_full_system_diff.py`
  takes ~7 minutes (8 dual-VM simulations).
- **Active-heating control parity (resolved 2026-11-13)**: the `0x20000EA4`
  (`maxd`) divergence was the `Heater_CalcPowerAndLimit` divisor pair described
  above, not the deadband path. With the differential inputs stock actually
  reads, the old image produced `50` where stock produced `950`. After the
  fix, `NormalBuildControlParityTests.test_01_active_closed_loop_power_parity`
  boots both images, inserts a tip, drives ADC3 DMA `(vbus, tip current)`
  pairs, raises TIM1 CC4 (`IRQ 27`, SR bit `0x10`) with an advancing DMA
  counter, and compares limit, PID request, CCR4, current/voltage/RMS,
  temperature and target every virtual millisecond after a 60 ms histogram
  warm-up. It passes. The former warm-up discrepancy was the `Filter_U16`
  overwrite of `rms_pow_w`; the corrected build keeps the instantaneous RMS
  value and the steady-state limit remains 950. A residual few-millisecond
  CC4-delivery lag remains harness timing (the two images execute different
  instruction counts before the fixed virtual-ms injection boundary), not a
  firmware value mismatch. The harness still models the DMA counter and ADC
  conversions coarsely; this is integrated emulation, not physical timing.
- **2026-11-14 Differential & Manifest Expansion (`20/20` suites in `tests/test_differential.py`, `8/8` in `tests/test_full_system_diff.py`, `352` routines in `reference/v128.json`)**:
  - `src/comm.c`, `src/heater_pwm.c`, `src/hal_drivers.c`, `src/adc_cal.c`,
    `src/input.c`, `src/flash_cfg.c`, and `src/rtos_libc.c` were audited and
    aligned with stock instructions (`Fan_SetPWM`, `TIM1_SetDuty`, `TIM0_SetFreq`,
    `Heater_EmergencyOff`, `Hardware_PostInit`, `UART_Init`, `UART_CheckRxIdle`,
    `Comm_HandleFrame`, `Tool_SensorGpioInit`, `Encoder_Init`,
    `Flash_PrefetchBufferCmd`, `PWR_BackupAccessCmd`, `BKP_TamperPinCmd`, and
    `tc22_sprintf` vs stock `__2sprintf` at `0x0802A0D8`).
  - Added `test_comm_input_flash_heater_parity()` (19th suite) and
    `test_rtos_libc_and_sprintf_parity()` (20th suite) to
    `tests/test_differential.py`. All 20/20 differential suites, 8/8 dual-VM
    full-system tests (`tests/test_full_system_diff.py`), and 45/45 UI screen
    parity tests (`tests/verify_screens_parity.py`) pass.
- **2026-11-14 Stage A Backlight Hardware Fix (`TIM4_CH4` / `PB9`)**:
  - Real-hardware dry-run Stage A boot flashed `build/tc22_fw_dryrun.bin`
    (`c6b33879...`), showed the bootloader Geeboon logo briefly, and then went
    black while encoder/button buzzer ticks remained active. Stock disassembly
    and dual-VM peripheral diff isolated the cause in `src/ui_main.c`:
    `Backlight_TimInit` (`0x08034670`) and `Backlight_SetLevel` (`0x08034720`)
    called `TIM_OC2Init` / `TIM_SetCCR2` instead of `TIM_OC4Init`
    (`0x080317D8`) / `TIM_SetCCR4` (`0x080318D0`) on `TIM4` (`PB9`), leaving
    `TIM4_CCMR2 = 0`, `TIM4_CCER = 0x10`, and `TIM4_CCR4 = 0` so `PB9` dropped
    low when `Backlight_GpioInit` switched it to `AF_PP`.
  - Fixed `src/ui_main.c` to use `TIM_OC4Init` and `TIM_SetCCR4`, corrected
    stale `TIM_OC*` / `TIM_SetCCR*` address labels in `src/hal_drivers.c` and
    `src/comm.c`, and extended `test_03_hw_peripherals_pb0_usart1_fan` in
    `tests/test_full_system_diff.py` to assert `PB9` (`GPIOB_CRH`) and full
    `TIM4_CH4` init + runtime `Backlight_SetLevel` (`TIM4->CCR4`) parity.
  - Updated artifacts (369,152 bytes; verified via `tests/verify_build.py`,
    `make verify-reconstruction`, `20/20` `tests/test_differential.py`, `8/8`
    `tests/test_full_system_diff.py`, `tests/test_e2e_unicorn.py`, and
    `45/45` `tests/verify_screens_parity.py`):
    - `build/tc22_fw.bin`: `39eabd85449ca49aef64f16d449e2b3ce0bccd56848eece873fd2560f7dec496`
    - `build/tc22_fw_dryrun.bin`: `ecce99da487bde79fc5e081257fa44c8f30570c43667ef6bca12b556054ec6b8`
- **2026-11-14 Part B Repository Reconstruction (Named Assets, Named SRAM Init, Deep Audit)**:
  - **B1 (Named ROM Asset Tables)**: Removed `src/stock_assets.bin` and
    `src/stock_picbin.bin`; all bitmaps, fonts, GBK glyph tables, power bar
    gradients, style colors, and background images are now compiled from
    `src/rom_assets.h`, `src/rom_assets_icons.c`, `src/rom_assets_gbk.c`,
    `src/rom_assets_fonts.c`, `src/style_assets.c`, and `src/bg_image_assets.c`,
    producing byte-identical flash asset partitions (`tests/verify_build.py`).
  - **B2 (Named SRAM Initializers)**: Removed `src/stock_scatter.bin` and
    boot-time scatter decompression; `Data_InitNamedSram()` in
    `src/sram_data.c` initializes the pre-relocation SRAM region before
    `r128_relocate_data()` in stock's two-region RW-then-ZI order
    (`0x20000000..0x20001E21` cleared/populated before clearing
    `0x20001E24..0x20003B07`) while preserving reset/relocation invariants.
  - **B3 (Module & Manifest Audit)**:
    - `src/buzzer.c` (`Buzzer_Init` at `0x080309E0`): reordered to
      `Buzzer_TimInit(); Buzzer_GpioInit();` matching stock initialization order.
    - `src/main.c` (`main` task creation): restored stock task creation order
      and task names (`"vPanel"`, `"vKey"`, `"main"`, `"communication"`),
      eliminating swapped `Task_ControlLoop`/`Task_InputAndFan` heap/stack
      placement.
    - `src/hal_drivers.c`: fixed `TIM_TimeBaseInit` timer-class applicability
      checks (`TIM1/8/2/3/4/5` counter mode, skip `TIM6/7` clock division,
      `TIM1/8/15/16/17` repetition counter) and `DMA_DeInit` DMA2 upper
      channel bound (`<= 0x40020458U`).
    - `src/comm.c`: renamed misnamed `0x08030F70` `Comm_StrStr` to
      `Comm_StrChr`, implemented `Comm_FindStr` (`0x0803720C`), and changed
      `Comm_HandleFrame` early-exit `break;` to `return;`.
    - Expanded `tests/test_differential.py` with regression tests for
      `DMA_DeInit`, `TIM_TimeBaseInit`, `Buzzer_Init` MMIO sequence,
      `Comm_HandleFrame`, `Comm_StrChr`, `Comm_FindStr`, and
      `Comm_MatchPrefix`.
    - Cleaned and expanded `reference/v128.json` from `352` to `444` validated
      routines (corrected mislabeled soft-float EABI helpers, UI/SPL slices,
      and literal-pool fragments; annotated all `reconstruction/` routines and
      bounded UI/HAL/runtime routines).
  - Rebuilt Part B artifacts (`369,152` bytes):
    - `build/tc22_fw.bin`: `fc75bf04162a4d3b2fd774dcb719f196e719d8a7982b290f6ca84fe8752688e5`
    - `build/tc22_fw_dryrun.bin`: `7ce31ed30311677369eb57cc5a9cd1629303c14f17022c104dc2f79533801416`
- **Remaining unrecovered / unaudited scope**:
  - `reference/v128.json` now bounds **444 routines** across `0x08028B68..0x08039BF8`
    (`390` `reconstructed_and_verified`, `51` `disassembled_stock_helper`, `2`
    scatter reference routines in `reconstruction/scatter128.c`, `1` non-returning
    `r128_task_exit_error`). Because GCC 9.2.1 (`arm-none-eabi-gcc`) differs
    from the original ARMCC/Keil compiler code generation, the code section
    (`0x08028B68..0x0803A23C`) is verified by isolated/integrated differential
    emulation rather than byte identity.
  - Of the `51` `disassembled_stock_helper` entries, compiler/C-library helpers
    (ARM soft-float EABI, `_vfprintf_core`, `ldexp`, `_dfrexp`, `__rt_*`) are
    supplied by GCC/newlib equivalents (`src/rtos_libc.c`), while several small
    stock sub-helpers (`ADC3_Init_0803198a`, `ADC3_DmaInit_08031a92`,
    `ADC2_GpioInit_080365cc`, `Menu_RestoreListCallbacks_0802aa08`,
    `Tool_MaskEncode_0802c914`, `TIM_GetITStatus_080318d6`, etc.) are folded
    into their calling `src/` functions rather than emitted as standalone
    symbols.
  - **Physical hardware bench confirmation (2026-11-14)**:
    - Authorized by the user and flashed (`build/tc22_fw.bin`, SHA-256
      `fc75bf04162a4d3b2fd774dcb719f196e719d8a7982b290f6ca84fe8752688e5`) via
      `mcopy` to the TC22 USB MSD bootloader (`GEEBOON-MSD`).
    - Confirmed on hardware with **T245 cartridges**: cold/hot tip detection,
      heating & step response, settings UI & flash persistence, sleep stand
      detection, and scalding protection behave equivalently to stock `v1.28`.
    - **Recorded caveats (still unverified on physical hardware)**:
      - Non-T245 cartridges (`T12`, `C210`, `C115`, `C470`), USART1 `AT` serial
        commands, and quantitative tip-temperature meter calibration were not
        bench-tested on the reconstructed build.
      - `.text` (`0x08028B68..0x0803A23C`) is compiled with GCC 9.2.1 rather
        than the original ARMCC/Keil compiler and therefore is not byte-identical
        to stock, even though isolated/integrated Unicorn emulation (`make
        verify-reconstruction && make verify`) and T245 hardware operation match.
      - USB-C MSD bootloader flashing (`0x08000000..0x0800BFFF`) is stock
        bootloader behavior outside the `0x0800C000` application firmware.

## Next recovery sequence

1. **Completed** for the existing suite (guarded system/screen reruns pass
   `8/8` and `45/45` under Unicorn 2.1.3).
2. **Done** for pointer fixups (`r128_relocate_data()` runs before `main()` in
   `src/startup.c`) and for named SRAM initialization (`Data_InitNamedSram()` in
   `src/sram_data.c` replaces runtime scatter decompression).
3. **Done** for named C flash asset and SRAM data tables (`B1`/`B2` removed the
   raw `stock_assets.bin`, `stock_picbin.bin`, `stock_style.bin`, and
   `stock_scatter.bin` embeds). Remaining compiler/library provenance work
   covers original ARMCC compiler/FreeRTOS release matching and byte-level
   `.text` diff accounting (`0x08028B68..0x0803A23C`).
4. **Active-heating divergence resolved and covered** by the corrected
   `Heater_CalcPowerAndLimit` divisors, the input-accurate differential fixture,
   and `NormalBuildControlParityTests`. Instruction-level audits and bounded
   `reference/v128.json` entries now cover `444` routines; remaining work is
   optional compiler/library provenance matching for byte identity and replacing
   any remaining timing tolerances in integrated emulation tests.
   - **Stage B `TOOL ERR` & peripheral/DMA parity fixes (2026-11-14)**:
     Capstone/Unicorn audits (including `tools/deepseek_worker.py` triaged
     against stock disassembly at `0x0800C000`) identified four control/ADC
     divergences between `src/` and stock v1.28:
     - `src/main.c`: replaced `RCC_ADCCLKConfig(0U)` with `RCC_LSEConfig(0U)`
       (`0x0803055E` double-write to `RCC_BDCR`), avoiding pre-scheduler
       clobbering of `RCC->CFGR` `ADCPRE` (which had left ADCs at 36 MHz
       instead of 12 MHz).
     - `src/hal_drivers.c`: implemented `RCC_LSEConfig`; updated `TIM_StartAll`
       (`0x0803198A`) to run `RCC_AHBPeriphClockCmd(2U, 1U)` + `DMA_DeInit`,
       double-clear `ADC3->SR` (`~2U`), compute `ADC3->HTR`/`LTR` from `i_scale`
       (`0x20000566`) and `bi_dir` (`0x20000568`) instead of hardcoded
       `0x0800`/`0x0200`, and enable `AWDEN | AWDSGL` before `NVIC_Init` and
       `AWDIE` (`1U << 6`) after `NVIC_Init`; changed `TIM6_IRQHandler`
       (`0x080306BC`) `rc_w0` status clear from `&=` RMW to direct write
       `*tim6_sr = (uint16_t)~0x0001U`.
     - `src/adc_power.c`: updated `ADC_ProcessDmaWindow` (`0x08031B1E`) to guard
       resistance calculation on `eff_pow != 0U` (matching stock `cbz r2` +
       `sdiv`) instead of `curr_ma > 0U`, and added a zero-divisor guard on
       `rms_pow` (`scaled_duty == 0`).
     - Added `test_00_adc3_awd_rcc_and_idle_window_parity` in
       `tests/test_full_system_diff.py` covering static peripheral register parity,
       live `ADC3` AWD heating (`BKP_DR5=0x012C` and `0x8096`), and idle
       `duty == 0` DMA windows (`0x20000E06 == 0`).
5. Recover/verify flash persistence writes, USART1 communication, remaining UI
   paths and named source recovery (replacing `src/stock_assets.bin`,
   `src/stock_style.bin`, `src/stock_picbin.bin`). The image now packages the
   full 369,152-byte layout and zero-padding region, but code/rodata identity
   still requires byte-level accounting; inventory every byte range, not only
   direct BL targets.
6. Produce a reproducible build comparison that accounts for all differences:
   instruction selection, relocation, data, padding and intentional test variants.
   Do not report a similarity percentage as a heater-safety or parity guarantee.

Physical hardware verification with a T245 cartridge was completed by the user
on 2026-11-14 for the `v1.28` parity baseline (`v1.28` Git tag). Treat any
future custom firmware modifications (`v1.31+`) separately from stock `v1.28`
parity and keep `T12`/`C210`/`C115`/`C470` and `AT` serial caveats in mind.
