# TC22 Custom Firmware `v1.31` Implementation Plan

- **Base Source Tag:** `v1.28` (`935d45a`, validated parity baseline with T245 hardware verification)
- **Target Version:** `AppVER: 1.31`
- **Deferred Scope:** USB serial logging (`AT`/telemetry over USB CDC/UART) is explicitly **out of scope for `v1.31`** and will follow in a subsequent version after `v1.31` is validated on hardware.
- **Safety Rule (`AGENTS.md`):** Build and verify in Unicorn emulation first (`build/tc22_fw_dryrun.bin` and `build/tc22_fw.bin`); **never** flash hardware or energize a heater autonomously without explicit user authorization.

---

## 1. Objectives Summary

1. **Carry forward `v1.29` and `v1.30` Graph Theme improvements into the C source** (`tools/patch_v128.py` behavior):
   - Right-to-left strip-chart waveform scroll (`x = 20 + col` instead of `299 - col`, so newest samples appear on the right at `x = 299` and scroll left).
   - Decluttered Theme 1 header (large 80 px live Temperature `C` + live Power `W`, no dense 3x4 telemetry grid).
2. **Safety & Usability Defaults:**
   - Enable **Scalding Protection** by default (`g_sys_cfg[0x10U]` bit 7 = `1`).
   - Default to the **Improved Graph Theme** (Theme `1`: `g_sys_cfg[0x10U]` low nibble = `1`).
   - Handle **first-boot** (`Splash_LangKeyHandler`) and **existing-flash upgrade (`0x0800B800`)** behavior cleanly without wiping tip calibration.
3. **Graph Theme Scalding Protection UX (`src/ui_graph.c`):**
   - Clearly indicate when Scalding Protection is active (`Tool_GetState() == 3U`) and prompt the user to dock the iron on the stand before heating will start.
   - Occupy **zero permanent screen space** when inactive (`state != 3U`).
4. **Menu & Prompt Wording Overhaul + In-Dialog Descriptions (`src/ui_menu.c`, `src/ui_main.c`, `src/ui_graph.c`):**
   - Fix confirmed typos (`"Scalding Pprotection"`, `"Min input voltage "` trailing space, `"℃/w"` vs `"W/℃"` mismatch).
   - Improve confusing/Chinglish labels, acronyms (`PDST`, `DTC Inter`, `Shut wake up`, `Please fix the tool`), and `"Default"` theme naming (misleading once Graph Theme is default).
   - Add concise **in-dialog setting & option descriptions** inside the unused lower area (`y = 75..196`) of `UI_DialogDraw` (`300 x 165` white box) so users immediately understand what toggles and choices do.

---

## 2. Phase 1 — Version Bump, Branching & Parity Boundary

1. Create a working branch from `main` (which sits above the frozen `v1.28` tag), e.g. `git checkout -b feat/v131`.
2. Update displayed version to **`1.31`** in both locations:
   - `src/ui_main.c:719-724` (`Splash_DrawBootLogo`): change `(..., 1, 28)` -> `(..., 1, 31)`.
   - `src/ui_menu.c:793-796` (`Dlg_AboutDraw`): change `(..., 1, 28)` -> `(..., 1, 31)`.
3. Keep `tc22_app.ld` memory budget intact: `tests/verify_build.py` asserts `_etext <= 0x08040900` so stock `style` (`0x08040900..0x080409FF`) and `background` (`0x08040A00..0x080661FF`) partitions stay undisturbed (~`26.8 KB` of free code/rodata headroom remains between stock `_etext ~ 0x0803A004` and `0x08040900`).

---

## 3. Phase 2 — Port `v1.29` Scroll Fix & `v1.30` Decluttered Header (`src/ui_graph.c`)

Reference implementation: `tools/patch_v128.py` (`SCROLL_PATCH`, `DECLUTTER_BG_OFF`, `DECLUTTER_LBL_OFF`, `build_declutter_header_stub`).

1. **Waveform scroll direction (`src/ui_graph.c:436` in `UI_Theme1Draw`):**
   - Change:
     ```c
     LCD_DrawRGB565Bitmap((uint16_t)(299 - col), 97, 1, 133, (const uint8_t *)g_t1_col_buf);
     ```
   - To:
     ```c
     LCD_DrawRGB565Bitmap((uint16_t)(20 + col), 97, 1, 133, (const uint8_t *)g_t1_col_buf);
     ```
   - Double-check horizontal axis alignment on hardware/Unicorn (`col = 0` at `x = 20` is oldest `idx = (g_graph_idx + 1) % 280`, `col = 279` at `x = 299` is newest `g_graph_idx`, matching `v1.29`/`v1.30`).

2. **Remove dense telemetry bands and labels (`src/ui_graph.c:304-360`):**
   - Remove the two `0x630CU` horizontal background rectangles (`LCD_FillRectWH(150, 24, ...)` and `LCD_FillRectWH(150, 72, ...)`).
   - Remove all `Vin`/`PUL`/`AVE`/`Tip`/`EFF`/`LEK`/`AMB`/`MOS`/`N`/`TMP MOD` static label calls (`L330-360`), keeping only the `0%..100%` / `0..500` Y-axis ticks, `0S..28` X-axis labels, and `x = 19` vertical axis line (`L307-328`).

3. **Replace `T1_DrawLeftPanel()` + `T1_DrawStats()` (`L365-366`) with `T1_DrawHeaderV131()`:**
   - **Normal steady state** (matching `tools/patch_v128.py:110-226`):
     - Left block (`0xFFFFU` white on `0x0000U` black):
       - Temperature value at `(x = 6, y = 8)`, `size = 80` (`digits_40x80`, 3 digits = `120 px`), clamped to `"999"` for `live >= 999.0f`.
       - When `(g_error_flags & 0x01U) || (Tool_GetState() == 2U && live < 60.0f)`: draw `"---"` at `(6, 8, size=80)` (blank glyph `digits_40x80[10]` clears prior digits) followed by `"///"` at `(26, 21, size=54)` (`'/'` renders `-` in `digits_54x36`).
       - Unit `"C"` at `(x = 128, y = 52)`, `size = 32`, `0xFFFFU`.
     - Right block (`0x07E0U` green on `0x0000U` black):
       - Live power `g_power_w` formatted `"%3d"` at `(x = 172, y = 8)`, `size = 80`.
       - Unit `"W"` at `(x = 294, y = 52)`, `size = 32`, `0x07E0U`.
   - **Temporary setpoint overlay (`g_t1_banner_timer != 0U`, `L267-298`):**
     - Keep stock behavior untouched: rotating encoder shows full-screen `"Set Work Temp"` / `"Temp Locked!"` + 3 quick presets, then sets `g_t1_first_draw = 1U`.

---

## 4. Phase 3 — Graph Theme Scalding Protection & Fault Visibility (`src/ui_graph.c`)

### Behavior Verification in `v1.28`
- **Entry (`reconstruction/control128.c:41-42`):** When a tip finishes detection (`detected == 0`) while `!Tool_IsWakeTriggered()` and `!Tool_IsInStand()`, if `(g_settings.ui_theme_id >> 7) != 0` (`*(0x20000440) >> 7`), state transitions to `3` (`Scalding Protection`), holding target temp = `0.0f` and heater PWM duty = `0` (`control128.c:63, 71-73`).
- **Release (`src/tool_state.c:171-178`):** While `Tool_GetState() == 3U`, `Tool_StateMachine()` calls `Tool_StandResetWindow()`. As soon as `Tool_IsInStand() != 0U` (regardless of whether `Sleep Mode` is Shock Sensor, Sleep Base, or PDST), state leaves `3U` -> `1U` (`Sleeping`) and heater operation resumes normally.
- **Gap in `v1.30`:** `v1.30` suppressed `T1_DrawLeftPanel()` and never checked `Tool_GetState() == 3U`, leaving only static room temp + `0 W` with zero explanation of why heating is locked.

### Recommended Theme 1 Design (Zero Permanent Screen Space)

Track `static uint8_t s_t1_prev_state = 0xFFU;` and `static uint8_t s_t1_prev_mode = 0xFFU;` (reset in `UI_EnterTheme1()` and whenever `g_t1_first_draw != 0U` or `g_t1_banner_timer != 0U`).

- **When `Tool_GetState() != 3U` (and `g_error_flags == 0U`):**
  - If `s_t1_prev_state == 3U`, clear `LCD_Fill(150U, 0U, 319U, 95U, 0x0000U)` once before redrawing `0 W` so zero prompt artifacts linger.
  - Render the pure `v1.30` header (`Temp C` + `Power W`) — **0 permanent pixels consumed**.
- **When `Tool_GetState() == 3U` (`g_error_flags == 0U`):**
  - **Recommended Primary Layout (Right-Header Context Card `[x=152..316, y=3..93]`):**
    - While scalding protection is active, heater output is guaranteed `0 W`, so replacing the right `0 W` power quadrant (`x = 152..316, y = 3..93`, `164 x 90 px`) keeps **both** the 80 px live tip temperature on the left (`x = 6..144`, important safety feedback if a hot tip was swapped in!) **and** the scrolling temperature graph (`y = 97..229`) completely visible.
    - Draw only on entry (`s_t1_prev_state != 3U`) so frame redraws don't flicker:
      - `LCD_Fill(150U, 0U, 319U, 95U, 0x0000U);`
      - Rounded amber/red border (`UI_DrawRoundRect(152U, 4U, 164U, 88U, 6U, 0U, 0xFD20U)` or filled pill header bar `UI_DrawRoundRect(152U, 4U, 164U, 30U, 6U, 1U, 0xFD20U)`).
      - Line 1 (`y = 7, size = 24`): `GetLangString("\xB7\xC0\xCC\xCC\xB1\xA3\xBB\xA4", "SCALD LOCK")` (`10` chars × 12 px = `120 px`, black or white on amber `0xFD20U`).
      - Line 2 (`x = 158, y = 42, size = 16`): `GetLangString("\xC7\xEB\xBD\xAB\xC0\xD3\xCC\xFA\xB7\xC5\xC8\xEB\xD0\xDD\xC3\xDF\xD7\xF9", "Dock iron on stand")` (`18` chars × 8 px = `144 px`).
      - Line 3 (`x = 158, y = 62, size = 16`): `GetLangString("\xB9\xA4\xBE\xDF\xBD\xE2\xB3\xFD\xBA\xF3\xBF\xAA\xCA\xBC\xBC\xD3\xC8\xC8", "to start heating")` (`16` chars × 8 px = `128 px`).
      *(Verify exact GBK 16 px character count for Chinese strings: `请将烙铁放入休眠座` = 8 CN chars = `128 px`, fits inside `156 px`! Note `"工具解除后开始加热"` is 9 CN chars = `144 px`, fits too; `LCD_ShowString_std(..., max_w=156, ...)` centers both cleanly.)*
- **Alternative Layout B (Graph-Area Modal Overlay Card):**
  - If larger `24 px` prompt text is preferred over keeping the idle `0 W` graph visible, draw a `264 x 96 px` modal card (`x = 28..292, y = 114..210`) over the graph area while `Tool_GetState() == 3U` (skipping column blits in `[114..210]` during `state == 3U`), and set `g_t1_first_draw = 1U` upon transition out of `3U`.
- **Bonus Critical Fault Guard (`g_error_flags`):**
  - In `v1.30`, non-bit0 faults (`0x02` Voltage Err, `0x04` OverCurrent, `0x08` Open Circuit, `0x10` Tool Protection) weren't shown on Theme 1 either. Adding the same right-header card (`x = 152..316, y = 4..92`, red `0xF800U` border) for `err != 0U && !(err & 0x01U)` (with `0x01` still showing `///` + `"NO TOOL"` / `"TOOL ERR"` in the right card) eliminates silent lockouts while using zero permanent space during normal operation!

---

## 5. Phase 4 — Default Settings, First-Boot & Flash Migration (`src/flash_cfg.c`, `src/main.c`, `src/ui_main.c`)

1. **Defaults bitfield (`src/flash_cfg.c:197` in `Settings_ResetDefaults`):**
   - Verified layout of `g_sys_cfg[0x10U]` (`g_settings.ui_theme_id`, `0x20000440`):
     - Bits `3..0` (`& 0x0F`): UI Theme (`0` = Standard/Classic, `1` = Graph).
     - Bit `4` (`0x10`): preserved `1` from stock `0x30U`.
     - Bit `5` (`0x20`): Shut wake mode (`0` = PressKnob, `1` = ExitSleep).
     - Bit `6` (`0x40`): PIN Enable (`0` = Disable, `1` = Enable).
     - Bit `7` (`0x80`): Scalding Protection (`0` = Disable, `1` = Enable).
   - Stock `v1.28`: `s8[0x010U] = 0x30U;` (`theme = 0, shut_wake = 1, pin = 0, scald = 0`).
   - Change in `v1.31`:
     ```c
     s8[0x010U] = 0xB1U; /* theme=1 (Graph), shut_wake=1, pin=0, scald=1 (Enabled) */
     ```
2. **Fix hardcoded Theme 0 entry after First-Boot Language Selection (`src/ui_main.c:763`):**
   - `Splash_LangKeyHandler` currently calls `UI_EnterTheme0();` regardless of `g_sys_cfg[0x10U]`.
   - Change line `763` from `UI_EnterTheme0();` to `UI_SelectTheme();`.
3. **Fix `UI_EnterTheme1_Reset()` theme index bug (`src/ui_main.c:543`):**
   - Currently sets `g_t0.cur_theme_idx = 0U;` before calling `g_t0.theme_fn[1]()`, causing `Change Theme` (`UI_CycleTheme()`) to stay stuck in Theme 1 on first click.
   - Change line `543` from `g_t0.cur_theme_idx = 0U;` to `g_t0.cur_theme_idx = 1U;`.
4. **Upgrade Persistence Handling for Existing Flash (`src/main.c:220-228`):**
   - `Board_InitFromBkp()` checks `*(0x0800B800U) == 0x130U` and copies the saved 304-byte config from flash page `0x0800B800`, skipping `Settings_ResetDefaults()`.
   - Therefore, stations already running `v1.28`/`v1.30` will retain `theme = 0` and `scald = 0` after flashing `v1.31` unless handled.
   - **Recommended Migration Strategy (Non-Destructive, Preserves Tip Calibration):**
     - Audit unused constant bytes in `Settings_ResetDefaults()` (`src/flash_cfg.c:171-437`, e.g., `s8[0x013U]` alignment padding in `tc22_settings_t` — verify with `grep` across all `src/` & `reconstruction/` that offset `0x13U` is never read/written by stock or AT serial commands!).
     - Set migration version byte (e.g. `s8[0x013U] = 0x31U;` in `Settings_ResetDefaults()`).
     - In `Board_InitFromBkp()` after loading `0x0800B800` when `header == 0x130U`: if `base[0x13U] != 0x31U`, preserve all calibration, PID, DTC, PIN, and setpoint values, apply `base[0x10U] = (uint8_t)((base[0x10U] & 0xF0U) | 0x81U)`, set `base[0x13U] = 0x31U`, and mark settings dirty (`Flash_MarkDirty()`) so upgraded users automatically receive Graph Theme + Scalding Protection on first boot without losing tip calibration (and can still disable/change either afterward cleanly!).

---

## 6. Phase 5 — Menu, Dialog, and Status Wording Audit (`src/ui_menu.c`, `src/ui_main.c`, `src/ui_graph.c`)

### Display Geometry Constraints (Verified in `src/ui_menu.c`)
- `Menu_DrawRow` (`L309-331`, `24 px` font = `12 px/ASCII`):
  - Root list (`aux != NULL`): `x_text = 61`, `x_right = 293` -> **`232 px` = max 19 ASCII chars**.
  - Submenus (`aux == NULL`): `x_text = 10`, `x_right = 293` -> **`283 px` = max 23 ASCII chars**.
- `UI_DrawDialogTitle` (`L339`): currently `max_w = 240U` (`20 chars`), unlike `UI_MenuDrawHeader` (`L263`) which uses `max_w = 300U` (`25 chars`).
  - **Recommended fix (`src/ui_menu.c:339`):** widen `UI_DrawDialogTitle` `max_w` to `300U` (and `y = 5U` to center vertically in the `35 px` header bar, matching `Menu_DrawHeader`), preventing accidental wrapping of 21–24 char submenu titles.

### Complete Wording & Fix Proposal Table

#### A. Objective Typos, Whitespace & Unit Bugs (High Priority)
| Location | Current String | Issue | Proposed `v1.31` String | Width (`24px` / chars) |
| :--- | :--- | :--- | :--- | :--- |
| `ui_menu.c:1634` | `"Scalding Pprotection"` | Double `P` typo | `"Scalding Protection"` | 19 chars (228 px) |
| `ui_menu.c:1624` | `"Min input voltage "` | Trailing space + case | `"Min Input Voltage"` | 17 chars (204 px) |
| `ui_menu.c:1726` | unit `"℃/w"` | Lowercase `w` | unit `"℃/W"` | Unit |
| `ui_menu.c:1498` | `"%2.1fW/\xA1\xE6"` | Formula in `thermocouple.c:664` computes `+Δ°C = ΔW * ratio`, so unit is `°C/W`, not `W/°C` | `"%2.1f\xA1\xE6/W"` | Fits 300 px |
| `ui_menu.c:1654,1656` | unit `"S"`, `"Min"` | Uppercase `"S"`, mixed | `"s"`, `"min"` | Unit |
| `ui_main.c:924` | `"Please fix the tool"` | Chinglish ("install tool") | `"Insert soldering tip"` | 20 chars |
| `ui_main.c:893` | `"Tool cannot work on the voltage"` | Awkward English | `"Input voltage out of range"` | Wraps cleanly |
| `ui_main.c:1010-1012` | `"ScaldingProtect"` / `"Put tool on stand to release."` | Missing space; robotic prompt | `"Scald Protection"` / `"Dock iron on stand to heat."` | 16 / 27 chars |

#### B. Confusing Labels, Opaque Acronyms & Naming Consistency
| Location | Current String (CN Source) | Why Unclear | Proposed `v1.31` String | Width |
| :--- | :--- | :--- | :--- | :--- |
| `ui_menu.c:1604` | `"Station"` (`主机设置`) | Bare noun | `"Station Settings"` | 16 chars (<=19 root) |
| `ui_menu.c:1606` | `"Tools"` (`工具设置`) | Sounds like utility tools; note header uses `Tools-<Tip>` | `"Tool Settings"` (header `Tool Settings-C245`, 18 chars) | 13 chars (<=19 root) |
| `ui_menu.c:1610` | `"Restore"` (`恢复出厂`) | Unclear what is restored (erases tip cal!) | `"Factory Reset"` | 13 chars (<=19 root) |
| `ui_menu.c:1618-1622` | `"Set max temp"` / `"Set min temp"` / `"Set temp step"` | Verbose `"Set..."`, inconsistent lowercase | `"Max Temp Limit"` / `"Min Temp Limit"` / `"Temp Step Size"` | 14 chars each |
| `ui_menu.c:1626` + `L901-902` | `"Theme"` -> `"Default"` (`标准`), `"Graphics"` (`曲线图表`) | `"Default"` is misleading once Graph Theme is default | `"Home Theme"` -> **`"Classic"`**, **`"Graph"`** | 10 chars; 7 / 5 |
| `ui_menu.c:1628` + `L930-931` | `"Shut wake up"` -> `"PressKnob"` / `"ExitSleep"` | `"Shut wake up"` unclear; `"ExitSleep"` actually means lifting from stand OR pressing knob | `"Shutdown Wake"` -> **`"Knob Only"`**, **`"Stand / Knob"`** | 13 chars; 9 / 12 |
| `ui_menu.c:1630,1632` | `"Buzzer volume"`, `"LCD brightness"` | Inconsistent lowercase | `"Buzzer Volume"`, `"LCD Brightness"` | 13 / 14 chars |
| `ui_menu.c:1644,1646` + `L871-873` | `"DebugInf"`, `"Display Temp. Mode"` -> `"RealTime"`/`"Natural"`/`"Stable"` | Abbreviated factory labels | `"Debug Info"`, `"Temp Smoothing"` -> **`"Real-Time"`**, **`"Natural"`**, **`"Stable"`** | 10 / 14 chars |
| `ui_menu.c:1652-1660` | `"Set Sleep Temp."`, `"Delay Sleep Time"`, `"Delay Shut Time"`, `"Peak power"` | Wordy / inconsistent periods & case | `"Sleep Temp"`, `"Sleep Delay"`, `"Shutdown Delay"`, `"Max Power"` | 10..14 chars |
| `ui_menu.c:1658` + `L1225-1227` | `"Sleep Mode"` -> `"Shock Sensor"`, `"Sleep Base"`, `"PDST"` | `"Sleep Base"` vs `"stand"`; `"PDST"` unexplained acronym | **`"Shock Sensor"`**, **`"Stand Sensor"`**, **`"Power Drop"`** | 12 / 12 / 10 |
| `ui_menu.c:1672` | `"PDST Value"` (`功率休眠阈值`) | Opaque acronym (`PDST`) | `"Sleep Power Min"` (or `"Power Sleep Limit"`) | 15 / 17 chars |
| `ui_menu.c:1662,1678-1684` | `"Temp Level"` / `"Temp level value 1..3"` / `"Temp Level Enable"` | Long, non-obvious what "Level" means | `"Quick Presets"` / `"Preset 1..3 Temp"` / `"Enable Presets"` | 13 / 16 / 14 chars |
| `ui_menu.c:1664` | `"Offset Temp."` | Trailing period | `"Temp Offset"` | 11 chars |
| `ui_menu.c:1690-1696,1373,1391,1395` | `"Cal 150℃"` / `"Adjust:%2.1f%%"` / `"Test temp is:%3d℃"` / `"Wait, adjusting..."` | Awkward calibration prompt | Keep `"Cal 150℃..450℃"` / `"Trim: %2.1f%%"` / `"Measured %3d℃?"` / `"Stabilizing..."` | Clean fit |
| `ui_menu.c:1668,1708-1712` | `"Control_Zone"`, `"Max_Out"`, `"PID_Freq"` | Underscores from code names | `"PID Control Zone"`, `"Max PID Output"`, `"PID Frequency"` | 16 / 14 / 13 |
| `ui_menu.c:1670,1718-1726` | `"DTC"` / `"DTC Enable"` / `"DTC Inter"` / `"DTC Min Temp"` / `"DTC Max Temp"` / `"DTC Ratio"` | `"DTC"` and `"Inter"` are cryptic to users | `"Dynamic Boost"` / `"Enable Boost"` / `"Trigger Power"` / `"Min Boost Temp"` / `"Max Boost Temp"` / `"Boost Ratio"` | 11..14 chars |
| `ui_main.c:975,979,1051,1055,1059,1114-1115`, `ui_graph.c:273-274` | `"Sleep SetTemp"`, `"Delay to Shut:"`, `"  To Sleep:%02d:%02d"`, `"DTC On:"`, `"Working,Set:"`, `"Lock Temp."`, `"Set work temp"` | Missing spaces, cramped labels | `"Sleep Temp: %d℃"`, `"Shutdown in:"`, `"Idle Sleep: %02d:%02d"`, `"Boost:%3d℃+%2d℃"`, `"Heating Set:%3d℃"`, `"Temp Locked!"`, `"Set Work Temp"` | Fits Theme 0/1 boxes |

---

## 7. Phase 6 — In-Dialog Setting Descriptions (`src/ui_menu.c`)

### Architecture (CRITICAL SRAM Layout Constraint)
`menu_item_t` (`0x24` B), `menu_page_t` (`0x20` B), and `menu_dlg_t` (`0x2C` B) sit at fixed, contiguous SRAM addresses (`0x2000020C..`, `0x20001644..`, `0x20003A80`) enforced by `_Static_assert` (`src/ui_menu.c:99-140`). **Do NOT resize `menu_item_t`, `menu_page_t`, or `menu_dlg_t`.**

Instead:
1. Keep structs at their exact binary sizes.
2. Add a read-only (`static const`) helper in `src/ui_menu.c`:
   ```c
   static const char *UI_DialogGetDesc(const menu_item_t *item, int32_t val);
   ```
   Keyed on `item` pointer (`&g_station_items[i]`, `&g_tools_items[i]`, `&g_temp_level_items[i]`, `&g_pid_items[i]`, `&g_dtc_items[i]`, `&g_root_items[3]`) + `val` so toggles & multi-choice items return **option-specific live help**!
3. Use the unused lower portion of the dialog's `300 x 165` white box (`UI_DrawDialogTitle` fills `(10, 35, 310, 200)` white at `dirty == 2U`, whereas value/choice text ends at `y = 69`):
   - Excluded custom screens: `Dlg_AboutDraw` (draws black full-screen `26..240`) and `Dlg_Cal_Draw` (uses `y = 35..110`; optional calibration hint can live at `y = 122..196`).
   - When `dirty == 2U` (once on dialog open): draw divider line `LCD_DrawHLine(16U, 75U, 288U, 0xC618U);`.
   - Maintain a local cache (`s_dlg_last_item`, `s_dlg_last_val`) reset on `UI_EnterDialogScreen`: whenever `desc != NULL` and (`dirty != 0` or choice changed), clear `(16U, 80U, 304U, 196U, 0xFFFFU)` and render:
     ```c
     LCD_ShowString_big(desc, 16U, 82U, 288U, 112U, 16U, 0x3186U, 0xFFFFU, 0U);
     ```
     - **Geometry:** `size = 16` (`8 x 16` ASCII, `16 x 16` GBK) -> **`36` ASCII chars/line × up to `7` lines**. Format every description string with explicit `\n` breaks at `<= 34` chars/line because `LCD_ShowString_big` wraps mid-word if a line exceeds `288 px`.
     - **Flicker prevention:** `UI_DialogDraw` refreshes every 200 ms even when `dirty == 0U`; gating description redraw on `val`/dialog entry prevents flicker and SPI/8080 bus overhead.

### Recommended Setting & Option Descriptions (for `UI_DialogGetDesc`)

#### Toggle & Multi-Choice Settings (Dynamic by `val`!)
- **Theme / Home Theme (`g_station_items[4]`):**
  - `0` (`Classic`): `"Classic numeric display with\nlarge setpoint & tool icon.\nPress knob x2 to switch fast."`
  - `1` (`Graph`): `"Decluttered Temp (C) & Power (W)\nheader with 28s live graph.\nPress knob x2 to switch fast."`
- **Shutdown Wake (`g_station_items[5]`):**
  - `0` (`Knob Only`): `"Stay in shutdown until you press\nthe rotary knob to wake."`
  - `1` (`Stand / Knob`): `"Auto-wake when lifted from stand\n(Sleep Base mode) or on knob press."`
- **Scalding Protection (`g_station_items[8]`):**
  - `0` (`Disable`): `"Heater starts immediately on power-\nup or tip swap. Use caution!"`
  - `1` (`Enable`): `"Blocks heating on power-up or tip\nswap until docked on stand once."`
- **Temp Lock (`g_station_items[10]`):**
  - `0` (`Disable`): `"Encoder & preset buttons can\nadjust target temperature freely."`
  - `1` (`Enable`): `"Locks target temp & presets to\nprevent accidental changes."`
- **PIN Enable (`g_station_items[11]`):**
  - `0` (`Disable`): `"Settings menu opens immediately\non long press without a PIN."`
  - `1` (`Enable`): `"Requires 4-digit PIN before\nentering the settings menu."`
- **Temp Display Smoothing (`g_station_items[14]`, factory):**
  - `0` (`Real-Time`): `"Shows unfiltered live tip reading\nwith no setpoint deadband."`
  - `1` (`Natural`): `"Snaps small -5..+2C ripples near\nsetpoint for steady readout."`
  - `2` (`Stable`): `"Wide -5..+10C smoothing window\nnear target temperature."`
- **Sleep Mode (`g_tools_items[3]`):**
  - `0` (`Shock Sensor`): `"Sleeps after idle timeout if no\nhandle motion is detected."`
  - `1` (`Stand Sensor`): `"Sleeps when docked on stand.\nWakes immediately when lifted."`
  - `2` (`Power Drop`): `"Sleeps if active heating power\nstays below Sleep Power Min."`
- **Quick Presets Enable (`g_temp_level_items[3]`):**
  - `0` (`Disable`): `"Rotating knob adjusts target\ntemperature step-by-step only."`
  - `1` (`Enable`): `"Enables 1-click Temp 1/2/3 preset\nbars on the main screen."`
- **Dynamic Boost / DTC Enable (`g_dtc_items[0]`):**
  - `0` (`Disable`): `"Holds constant setpoint temp\nregardless of soldering load."`
  - `1` (`Enable`): `"Temporarily boosts target temp\nwhen soldering power exceeds\nTrigger Power."`
- **Factory Reset (`g_root_items[3]`):**
  - `0` (`No`): `"Cancel and keep all current\nsettings and tip calibration."`
  - `1` (`Yes`): `"Resets ALL settings AND tip\ncalibration to defaults & reboots!"`

#### Numeric / Threshold Settings (Concise Static Descriptions)
- `Min Input Voltage`: `"Station cuts off heating if\nsupply drops below this voltage."`
- `Sleep Temp`: `"Reduced tip temp held during\nsleep to prolong tip life."`
- `Sleep Delay`: `"Idle seconds before sleeping\n(0 = immediate on Sleep Stand)."`
- `Shutdown Delay`: `"Minutes in sleep before heater\nshuts down completely (0 = off)."`
- `Sleep Power Min` (`PDST Value`): `"Watts threshold for Power Drop\nsleep mode wake/idle detection."`
- `Max Power` (`Peak power`): `"Caps maximum wattage delivered\nto the current tip cartridge."`
- `Temp Offset`: `"Fixed degC trim added to target\ntemperature (-80 to +80C)."`
- `Trigger Power` (`DTC Inter`): `"Load wattage needed before\nDynamic Boost adds extra temp."`
- `Min / Max Boost Temp`: `"Minimum/maximum degC boost added\nwhen Dynamic Boost triggers."`
- `Boost Ratio` (`DTC Ratio`): `"Extra degC added per Watt above\nTrigger Power (clamped Min..Max)."`

*(Chinese GBK equivalents can be added symmetrically via `GetLangString(cn_desc, en_desc)` if bilingual help is desired.)*

---

## 8. Phase 7 — Verification & Test Plan for `v1.31`

### Build & Automated Emulation Checks
1. **Unchanged / Must Keep Passing:**
   - `make all dry-run syntax-check verify-reconstruction`
   - `tests/verify_build.py` (ensures 369,152-byte image, `_etext <= 0x08040900`, intact vectors, ROM/style/background asset partitions, valid stack/SRAM).
   - `tests/test_differential.py` core control, PID, thermocouple, ADC/DMA, `Tool_StateMachine`, HAL, RTOS, `heater_pwm`, `comm` tests (exclude/adjust only the intentional `Settings_ResetDefaults` `s8[0x010U]` & `v1.31` UI deltas).
   - `tests/test_e2e_unicorn.py` (update expected text assertion only if splash/Graph header text checks exact `"345"`/`"0W"` format).
2. **New `tests/test_v131_ui.py` Unicorn Verification Suite (Required before hardware flash):**
   - **Defaults & First Boot:** Boot blank `0x0800B800` flash -> confirm `g_sys_cfg[0x10U] == 0xB1U`, choose English on language splash -> lands directly on **Theme 1 (Graph)**, not Theme 0; `About` & boot splash show `1.31`.
   - **Upgrade Migration:** Pre-seed `0x0800B800` with a captured `v1.28` settings block (`scald = 0`, `theme = 0`, custom `C245` calibration points & temp) -> boot `v1.31` -> verify calibration & custom temp are **preserved**, while `scald = 1` and `theme = 1` are enabled once and `Flash_MarkDirty()` is set.
   - **Theme 1 Declutter & Strip-Chart Scroll:** Seed synthetic `g_temp_history`/`g_pwr_history` impulse at newest sample -> verify column pixel appears on the right (`x = 299`) and shifts left across frames (`20 + col`), and upper header renders 80 px `C` + `W` without old `0x630C` stat table bands.
   - **Theme 1 Scalding Protection Prompt & Clean Clear:** Insert tip outside stand (`state == 3U`) -> verify header/alert shows scalding prompt & `Dock` instruction and `TIM1` heater duty remains `0`; dock iron (`Tool_IsInStand() == 1`) -> verify `state` leaves `3U`, prompt pixels are completely erased, and zero permanent space remains reserved.
   - **Menu & Dialog Layout Integrity:** Visit every menu page (`Root`, `Station`, `Tools`, `Temp Level`, `PID`, `DTC`, `Cal`) and dialog (`Enable`/`Disable`, `Theme`, `Shut Wake`, `Sleep Mode`, `Restore`, numeric settings) -> verify no `LCD_ShowString_*` draws outside `[x=10..310, y=0..200]` dialog bounds and dialog description box (`y=82..194`) updates cleanly without stale text overlap when toggling choices.
   - **Theme Switch Cycling:** Double-click Theme 0 <-> Theme 1 -> confirm `UI_EnterTheme1_Reset()` updates `g_t0.cur_theme_idx = 1U` and `Change Theme` toggles cleanly in both directions.

### Hardware Bench Verification Checklist (Explicit User Authorization Required Later)
1. Flash `build/tc22_fw_dryrun.bin` first (optional sanity) or `build/tc22_fw.bin` via `./tools/flash_tc22.sh`.
2. Boot **without** a tip inserted -> confirm splash `APP:1.31`, default **Graph Theme**, `---`/`///` `C`, `0 W`, no stray telemetry.
3. Insert `T245` tip outside stand -> verify heater stays `0 W` and Scalding Protection prompt urges docking on stand; dock handle on stand -> prompt clears cleanly and heating begins smoothly.
4. Confirm waveform adds newest samples on the right (`x = 299`) and scrolls **right-to-left** cleanly during heat-up step response.
5. Inspect `Menu -> Station` / `Tools` / `DTC` wording, `"Scalding Protection"` spelling, `"Classic"`/`"Graph"` theme toggle, and in-dialog description readability across dark/light contrasts.
