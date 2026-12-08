# TC22 v1.28 Memory Map, Addresses & Patch Reference

For the newly audited runtime map, use `reference/v128.json` and
`docs/V128_RECONSTRUCTION.md`. Some historical labels below were incorrect;
the newer record includes instruction evidence and corrections. In particular,
task requests 5 and 6 are clamped to priority 4 by stock `xTaskCreate`.

## Hardware & Memory Layout
- **Architecture:** ARM Cortex-M Thumb-2 (GigaDevice GD32-class; `RCC` at `0x40021000`)
- **Display:** 320 × 240 (`0x140` × `0xF0`) RGB565 TFT
- **Flash Layout:**
  - `0x08000000 – 0x0800BFFF` (48 KB): Protected `GEEBOON-MSD` USB Mass Storage Bootloader (`BootVER: 1.01`)
  - `0x0800C000 – 0x080661FF` (`369,152` bytes / `0x5A200`): Application Firmware (`fw_1.28.bin`)
    - `0x0800C000`: App Vector Table (`Initial SP = 0x20003F08`, `Reset_Handler = 0x08037D1D` at file offset `0x2BD1C`)
    - `0x08040900` (offset `0x34900`): `StyleColorAddr` (5 × uint16 RGB565 UI colors patched by `GBN_MAKER.exe`)
    - `0x08040A00 – 0x080661FF` (offset `0x34A00`, `153,600` bytes): 320×240 RGB565 background image (`picbinaddr`)

---

## Key Functions & Globals (Base `0x0800C000`)

### System & Boot
| Address | File Offset | Description |
| :--- | :--- | :--- |
| `0x08037988` | `0x2B988` | `SystemInit` (configures `RCC` at `0x40021000`, sets `VTOR` to `0x08000000`—wait: `mov.w r0, #0x8000000` before app VTOR or vector setup) |
| `0x08037D1C` | `0x2BD1C` | `Reset_Handler` (ARMCC pattern: calls `SystemInit`, jumps to `__main` at `0x08037F55`) |
| `0x08037336` | `0x2B336` | `About` screen `AppVER` minor (`movs r7, #0x1c` → `28` for `1.28`) |

### Global RAM Structures
| Address | Description |
| :--- | :--- |
| `0x20000430` | `g_settings` struct (`+0x0E` = Display Mode `0..2`, `+0x11` = Language, `+0x12D` = extra N TMP flag) |
| `0x200005C8` | `int16_t` Ambient temperature (`0.1 °C`, `AMB TMP`) |
| `0x20000DF8` | `uint16_t` `Vin OFF` (`mV`) |
| `0x20000DFC` | `uint16_t` `Vin ON` (`mV`) |
| `0x20000DFE` | `uint16_t` `PUL I` (`mA`) |
| `0x20000E04` | `uint16_t` `AVE I` (`mA`) |
| `0x20000E08` | `uint16_t` `Tip RES` (`mΩ`) |
| `0x20000E0E` | `uint16_t` `EFF POW` (Effective power in Watts) |
| `0x20000E9E` | `uint8_t` Error flags bitfield (bit 0: no tool, 1: voltage, 2: over-current, 3: open circuit, 4: tool prc) |
| `0x20000EAA` | `uint16_t` Graph ring-buffer write index (`0..279`) |
| `0x20000EBC` | `float` Live tip temperature (`°C`) |
| `0x20000EC0` | `uint32_t` Power duty permille (`0..1000` → `0..100%`) |
| `0x20000EC8` | `float` Target setpoint temperature (`°C`) |
| `0x20001340` | `uint16_t[280]` Graph power ring buffer |
| `0x200015C0` | `uint8_t` Tip cartridge model index (`C245`, etc.) |
| `0x200015D4` | Pointer to active preset config struct (`+0x00` active idx, `+0x28/+0x2A/+0x2C` presets, `+0x32` flags) |
| `0x20001E1A` | `int16_t` MOSFET temperature (`0.1 °C`, `MOS TMP`) |
| `0x20003768` | `g_graph_state` (`+0x000` `col_buf[133]`, `+0x10C` `init_pending`, `+0x10D` `set_popup_timer`, `+0x10E` `set_popup_init`, `+0x110` `last_preset_idx`) |
| `0x20003AE0` | Active screen draw callback pointer |
| `0x20003AE4` | Active screen input/key callback pointer |

### LCD & Graphics Primitives
| Address | Signature / Purpose |
| :--- | :--- |
| `0x0802A084` | `LCD_DrawProgressBar(x, y, w, h, fg, bg, val)` |
| `0x0802A0D8` | `sprintf` |
| `0x0802A118` | `LCD_ShowString_std` (standard font) |
| `0x0802A4B0` | `LCD_ShowChar_big` (supports sizes `12`, `16`, `24`, `32` full ASCII; `54` = `27×54` digits/`-`; `80` = `40×80` digits `0–9`) |
| `0x0802A7D4` | `LCD_ShowString_big(str, x, y, max_w, max_h, size, fg, bg, mode)` (`mode=0` opaque, `1` transparent) |
| `0x0802A8DA` | `LCD_WriteData8` |
| `0x0802A902` | `LCD_SetWindow(x1, y1, x2, y2)` |
| `0x0802A93C` | `LCD_Fill(x1, y1, x2, y2, color)` |
| `0x0802A97E` | `LCD_DrawPoint(x, y, color)` |
| `0x0802A9D0` | `GetLangString(cn_str, en_str)` |
| `0x0802AD76` | `GetToolState()` |
| `0x0802B948` | `memcpy` |
| `0x0802BCE4` | `LCD_DrawGraphBox(x, y, h, color)` |
| `0x0802C06C` | `LCD_FillRect(x, y, w, h, color)` |
| `0x0802C2A0` | `LCD_DrawRGB565Image(x, y, w, h, rgb565_ptr)` (expects byte-swapped RGB565) |
| `0x0802C2F4` | `LCD_DrawMonoBitmap(...)` |
| `0x0802DE84` | `LCD_FillRect` / clear wrapper |

---

## Graph Screen (`0x08028B68 – 0x08029DF8`)

- **Top-Left Panel (`0x08028B68 – 0x08028F33`):** Draws vertical power bar (`0x0802A084`), `%3d%%` duty, tool status/error (`SLP`, `NO TOOL`, etc.), `SET TMP`, and 54px live temperature (`0x20000EBC`).
- **Top-Right Telemetry Table (`0x08028F34 – 0x08029433`):** Draws 4×3 telemetry values (`Vin OFF`, `Vin ON`, `PUL I`, `AVE I`, `Tip MOD`, `Tip RES`, `EFF POW` at `0x20000E0E`, `LNK I`, `AMB TMP`, `MOS TMP`, `N TMP`, `TMP MOD`).
- **Plot Area:** `x = 20..299` (`280` columns = `0x118`), `y = 97..229` (`133` pixels tall = `0x85`).
- **Static Setup (`0x08029642 – 0x08029BD0`):**
  - `0x08029664 – 0x08029680`: Two `0x630C` dark-grey table row rectangles (`y=24` and `y=72`, `x=150`, `w=170`, `h=24`).
  - `0x08029690 – 0x0802973E`: Left Y-axis labels `0..100%` (green `0x07E0`, Power) and right Y-axis labels `0..500` (red `0xF800`, Temp).
  - `0x08029740 – 0x0802986E`: Bottom X-axis time labels `0S, 4, 8, 12, 16, 20, 24, 28` at `y = 229` (`0xE5`).
  - `0x08029880 – 0x08029BCC`: Static telemetry table labels (`Vin`, `OFF`, `ON`, `PUL`, `I`, `AVE`, `Tip`, `MOD`, `RES`, `EFF`, `POW`, `LNK`, `AMB`, `TMP`, `MOS`, etc.).
- **Per-Frame Ring-Buffer Loop (`0x08029BD2 – 0x08029DF8`):**
  - Calls `0x08028B68` (left panel) and `0x08028F34` (right telemetry table).
  - Loops `sb = 0` (oldest sample) to `279` (newest sample), building a 1×133 byte-swapped RGB565 column buffer in RAM (`0x20003768`), including dashed grid (`0x3084`) every 40 columns (`sb % 40 == 0`).
  - Draws column via `LCD_DrawRGB565Image(x, 97, 1, 133, col_buf)` at `0x08029DE6`.
- **Free Flash Padding:** `0x08040100 – 0x080408FF` (`2048` zero bytes immediately before `StyleColorAddr` at `0x08040900`) is unused and available for custom Thumb-2 code/patches.

---

## FreeRTOS Tasks, Heater PWM & PID Control Loop

### FreeRTOS Task Architecture (`main` at `0x080363D8`)
- **Task 1 (`0x080362ED`, stack `0x200`, prio `2`):** Calls `0x08036680()`, then loops every 2 ticks (`vTaskDelay(2)`) calling `0x080366D8()`.
- **Task 2 (`0x08036391`, stack `0x80`, prio `5`):** Loops every 10 ms (`vTaskDelay(10)`) calling:
  - `0x08036302`: Fan PWM control (monitors `g_power_permille >= 601`, `MOS_TMP`, `AMB_TMP` -> `0x0803685A`).
  - `0x0802C950`: Encoder / button input polling.
  - `0x080366FC`: Active screen UI / control tick (`g_screen_draw_cb` / `g_screen_key_cb`).
- **Task 3 (`0x080362C8`):** Loops every 2 ms calling `0x08032650` (flash settings save when `[g_settings + 0x140] != 0`, writing `0x98` halfwords to `0x0800B800`) and `0x0802F1FE` (tool Run/Sleep/Standby state machine).
- **Task 4 (`0x080363C0`):** Serial/USB handler (`115200` baud = `0x1C200`) looping every 1 ms calling `0x08036A2E`.

### Heater PWM & Thermocouple Timing (`TIM0` at `0x40012C00`)
- `0x0802E3A4` (`IRQ 25`, `TIM0_UP`): Sets heater gate (`GPIOB` `0x40010C00` pin `PB1`) according to `g_inst_duty` (`0x20000EB4`) and triggers `0x08031D90` (500-sample DMA RMS voltage/current/power calculation).
- `0x0802E3DE` (`IRQ 27`, `TIM0_CC`):
  - **CC4 (`0x10`):** Turns heater OFF (`PB1 = 0`) prior to thermocouple measurement; calls `0x08031B1E`.
  - **CC3 (`0x08`):** Blanks analog switch, samples ADC (`0x0802B584`), updates tip/reed/shake state (`0x0802F99A`, `0x0802F9D8`), calls `0x0802E660(g_inst_duty)` (`Heater_SetPWM`) and `0x0802B1E4` (`Graph_SampleAndFilter`).
- `0x0802E660` (`Heater_SetPWM`): Scales `0..1000` duty by power limit (`0x20000EA4`), clamps max duty to `900`, `980`, or `990` depending on `PID_Freq` (`0x20001A74`: `50` Hz or `373` Hz) to guarantee a thermocouple sampling window.

### Master Control & Graph Struct (`0x20000E4C`)
| Offset | Absolute Addr | Type / Purpose |
| :--- | :--- | :--- |
| `+0x52` | `0x20000E9E` | `uint8_t` `g_error_flags` (bit 0: no tool, 1: V, 2: OC, 3: open, 4: prc) |
| `+0x53` | `0x20000E9F` | `uint8_t` Tool state (`0`=Run, `1`=Sleep, `2/3`=Off/Standby) |
| `+0x58` | `0x20000EA4` | `uint16_t` Power limit % |
| `+0x5A` | `0x20000EA6` | `uint16_t` Heater disable / soft-start flag |
| `+0x5E` | `0x20000EAA` | `uint16_t` `g_graph_ring_idx` (`0..279`) |
| `+0x68` | `0x20000EB4` | `uint32_t` `g_inst_duty` (PID output `0..1000`) |
| `+0x70` | `0x20000EBC` | `float` `g_live_temp_c` (filtered tip temp °C) |
| `+0x74` | `0x20000EC0` | `uint32_t` `g_power_permille` (`0..1000`) |
| `+0x78` | `0x20000EC4` | `float` Raw/unfiltered tip temp °C |
| `+0x7C` | `0x20000EC8` | `float` `g_set_temp_c` (active target temp °C) |
| `+0x80` | `0x20000ECC` | `float` PID integral / state |
| `+0x94` | `0x20000EE0` | `float[280]` `g_graph_temp_buf` |
| `+0x4F4` | `0x20001340` | `uint16_t[280]` `g_graph_power_buf` |

- `0x0802ADBE` (`Thermocouple_And_PID_Step`): Reads raw thermocouple ADC (`0x2000375E`, `0x20003760`), runs fault detection, converts to °C (`0x0802F6C4`), selects active target setpoint (`0x20000EC8`), and calls `0x0802EF42` (PID compute) → `0x20000EB4`.

### Decompiled Source Map (`src/`) — 100% (`316/316` `bl` targets in `0x08028B68–0x08038FFF`)
| Source File | Flash Range | Key Functions |
| :--- | :--- | :--- |
| `src/ui_graph.c` | `0x08028B68–0x08029DF8` | Graph screen init, header, 280-sample plot |
| `src/lcd.c` | `0x0802A118–0x0802AC38`, `0x0802B9D8–0x0802C6CC` | `LCD_WriteBus8`, `LCD_SetAddrWindow`, `LCD_Fill`, `LCD_ShowString_std`/`big`, `LCD_DrawChar`, `LCD_DrawRGB565Image`, 2D primitives |
| `src/thermocouple.c` | `0x0802AD28–0x0802B5B0`, `0x0802E8A4–0x0802F790` | `Thermocouple_GetTargetTemp`, `Thermocouple_And_PID_Step`, `Graph_SampleAndFilter`, `Heater_ComputePwmDuty`, `ADC_SampleSwitch`, `Tip_ThermalGuardCheck`, `Tip_PowerLimitRamp`, `Tip_ApplyCalibration` |
| `src/hal_drivers.c` | `0x0802C800–0x0802C912`, `0x0802F7B4–0x0802F8DE`, `0x08030550–0x08030830`, `0x080314A8–0x08031B1C`, `0x08032104–0x0803218C`, `0x080326D4–0x08032A96` | `Encoder_Init`, `EXTI_ConfigEncoder`, `GPIO_*`, `RCC_*`, `TIM_*`, `NVIC_*`, `ADC_*`, `DMA_DeInit`, `Sort_U16`, `Sum_U16` |
| `src/input.c` | `0x0802C950–0x0802CA72` | `Input_PollKeys` (PA15, PB12–PB14), `Input_ReadKeyEvent`, `Input_ConsumePressFlag` |
| `src/heater_pwm.c` | `0x0802E3A4–0x0802E754` | `TIM0_UP_IRQHandler`, `TIM0_CC_IRQHandler`, `Heater_SetPWM`, `TIM0_SetFreq` |
| `src/pid.c` | `0x0802E966–0x0802EFA0`, `0x0802B1A2–0x0802B1E0` | `PID_Compute` (struct `0x200002E0`), `PID_UpdateFromPreset`, `Graph_GetTempSample` |
| `src/tool_state.c` | `0x0802F1FE–0x0802F5D0` | `Tool_StateMachine` (Run/Sleep/Standby), `Tool_DetectInit` |
| `src/adc_cal.c` | `0x0802F900–0x08030180`, `0x08032ACC–0x08032B5A` | `Tool_SensorGpioInit`, `Tool_ReadStandSensor`, `Tool_ReadTiltSensor`, `ADC_CalibrateAndInit`, `ADC_SampleAndFilterSensors`, `NTC_RawToTemp` |
| `src/buzzer.c` | `0x080309E0–0x08030A56`, `0x08036770–0x0803679A` | `Buzzer_Init`, `Buzzer_TimerInit` (`PB11`), `Buzzer_Beep`, `Buzzer_Tick` |
| `src/rtos_libc.c` | `0x0802B6D8–0x0802BBEC`, `0x0802CE68–0x0802E2E4`, `0x0802FA38–0x08030540`, `0x0803084C–0x08031380`, `0x08032B5C–0x08032E52`, `0x08035D9C`, `0x08037A4C–0x08037AB6` | FreeRTOS kernel/port/list/heap, `_printf_core`, `memcpy`/`memset`/`strcpy`/`strlen`/`abs`, ARM EABI soft-float runtime |
| `src/adc_power.c` | `0x08031B1E–0x08032040` | `ADC_ProcessDmaWindow`, `ADC_CalcAvgCurrent`, `ADC_CalcRmsPower` |
| `src/flash_cfg.c` | `0x080322B8–0x08032698`, `0x08032E5C–0x080330EC` | `Settings_ResetDefaults`, `Flash_SaveIfDirty` (`0x0800B800`), `Flash_MarkDirty`, `Flash_Unlock`/`ErasePage`/`ProgramHalfWord`, `BKP_*`, `PWR_BackupAccessCmd` |
| `src/main.c` | `0x080362C8–0x080366CA` | `main()`, FreeRTOS tasks (`Task_ControlLoop`, `Task_UI`, `Task_InputAndFan`, `Task_Comm`), `Fan_ControlStep` |
| `src/ui_main.c` | `0x080366D8–0x0803671C`, `0x0802CE0A–0x0802DFC0`, `0x080339DC–0x08034753` | `UI_Dispatch`, `UI_KeyDispatch`, `UI_SelectTheme`, `UI_DrawPowerBar`, `UI_NumericDraw`, `UI_MainScreenKeyHandler`, `Settings_SyncPreset`/`InitTable` (`0x08034754–0x080355F2` static UI data) |
| `src/comm.c` | `0x0803679C–0x08037230` | `Fan_TimerInit`, `Fan_SetPWM`, `UART_Init`, `UART_SendDma`, `UART_PollComm`, `Clock_Init`, `BKP_*`, AT serial command parser (`Comm_HandleFrame`, `Comm_DispatchCmd`) |
| `src/ui_menu.c` | `0x0802DF46`, `0x080355F4–0x08035660`, `0x08037336–0x080378B0` | `Menu_ProcessKeys`, `Menu_GetTempLimit`/`SetTempLimit`, `UI_EnterDialogScreen`, `UI_DialogDraw`, `UI_DialogKeyHandler`, `UI_AboutDrawDetails`, `Settings_FactoryResetAndReboot` |
| `src/startup.c` | `0x08037988–0x080379C6` | `SystemInit` (RCC reset, `SCB_VTOR`) |

### Applied Patch: Scroll Direction (`v1.29`)
- **Location:** `0x08029DD0 – 0x08029DD9` (file offset `0x1DDD0`)
- **Stock:** `x = 299 - sb` (`movw r0, #0x12b; mov r5, r1; sub.w r0, r0, sb`) → newest sample on left (`x=20`), scrolls right.
- **Patched:** `x = 20 + sb` (`movs r0, #0x14; nop; mov r5, r1; add.w r0, r0, sb`) → newest sample on right (`x=299`), scrolls left.


## 2026-11-13 continuation corrections

The previous function-address coverage table is a map of intended source counterparts, not proof of whole-firmware parity. `src/rtos_libc.c` currently implements a custom scheduler; it does not contain the original FreeRTOS kernel/port. The C image starts task 0 directly on PSP, uses its own PendSV/SysTick handlers, and leaves SVC as an unused `Default_Handler` alias.

The state-machine continuation verified `0x0802F992` as `Tool_StandResetWindow` (the tilt poller is `0x0802F9D8`), `0x0802E78C` as unsigned-integer-to-float conversion, and the mask-helper argument at `0x0802F226` as division by **six**, with byte truncation before clamping. Preset offset `+0x00` is a temperature, not an index. See [V128_STOCK_PARITY_FINDINGS.md](V128_STOCK_PARITY_FINDINGS.md) and [V128_RECONSTRUCTION.md](V128_RECONSTRUCTION.md) for verified parity scope and reproduction commands.
