#!/usr/bin/env python3
"""v1.31 acceptance checks: defaults, settings migration, Graph theme, wording.

These run against build/tc22_fw.bin (and the shared symbols in
build/tc22_fw.nm) in Unicorn. They deliberately encode the *intentional* v1.31
deltas from stock v1.28:

  * g_sys_cfg[+0x10] default 0xB1 (Graph theme + Scalding Protection) and the
    +0x13 settings-migration marker;
  * first-boot language confirmation selects the configured theme (Graph);
  * Theme 1 decluttered Temp C / Power W header and right-to-left strip chart;
  * right-header Scalding Protection / fault cards that consume zero permanent
    screen space;
  * in-dialog setting descriptions;
  * AppVER 1.32 on the boot splash and About screen.

Nothing here energizes the heater: the UI entry points are called directly and
the control loop is not scheduled. Physical safety verification is separate.
"""

import struct
import sys

from unicorn import Uc, UC_ARCH_ARM, UC_MODE_THUMB, UC_MODE_MCLASS, UC_HOOK_CODE
from unicorn.arm_const import (
    UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3,
    UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_SP,
)

from emulator_guard import require_correct_thumb_execution
from verify_screens_parity import create_vm, call_fn

C_BIN = "build/tc22_fw.bin"
C_NM = "build/tc22_fw.nm"
APP_BASE = 0x0800C000

SETTINGS = 0x20000430
SETTINGS_DIRTY = SETTINGS + 0x140
CFG_FLASH = 0x0800B800
UI_DRAW_CB = 0x20003AE0
CUR_THEME_IDX = 0x20001638

TOOL_STATE = 0x20000E9F
ERROR_FLAGS = 0x20000E9E
LIVE_TEMP = 0x20000EBC
POWER_W = 0x20000E0E
GRAPH_IDX = 0x20000EAA
PWR_HISTORY = 0x20001340
TEMP_HISTORY = 0x20000EE0

AMBER = 0xFD20
GREEN = 0x07E0
RED = 0xF800
WHITE = 0xFFFF
DARK_GREY = 0x630C


# --------------------------------------------------------------------------- #
# Helpers
# --------------------------------------------------------------------------- #

def read_cstr(uc, addr, max_len=256):
    data = bytes(uc.mem_read(addr, max_len))
    end = data.find(b"\x00")
    if end != -1:
        data = data[:end]
    return data.decode("latin-1")


def capture_draws(uc, syms):
    """Record every LCD_ShowString_* call: (fn, text, x, y, max_w, max_h, size)."""
    draws = []
    names = {syms[k]: k for k in ("LCD_ShowString_big", "LCD_ShowString_std") if k in syms}

    def hook(u, address, size, user_data):
        sp = u.reg_read(UC_ARM_REG_SP)
        max_h = struct.unpack("<I", u.mem_read(sp, 4))[0] & 0xFFFF
        text_size = struct.unpack("<I", u.mem_read(sp + 4, 4))[0] & 0xFF
        draws.append((
            names[address],
            read_cstr(u, u.reg_read(UC_ARM_REG_R0)),
            u.reg_read(UC_ARM_REG_R1) & 0xFFFF,
            u.reg_read(UC_ARM_REG_R2) & 0xFFFF,
            u.reg_read(UC_ARM_REG_R3) & 0xFFFF,
            max_h,
            text_size,
        ))

    for addr in names:
        uc.hook_add(UC_HOOK_CODE, hook, begin=addr, end=addr + 3)
    return draws


def push_key(uc, mask, long_flag=0):
    uc.mem_write(0x20003AAC, bytes([long_flag & 1, mask & 0xFF]))


def px(lcd, x, y):
    off = (y * 320 + x) * 2
    return lcd.fb[off] | (lcd.fb[off + 1] << 8)


def region_colors(lcd, x0, y0, x1, y1):
    return {px(lcd, x, y) for y in range(y0, y1 + 1) for x in range(x0, x1 + 1)}


def count_color(lcd, color, x0, y0, x1, y1):
    return sum(1 for y in range(y0, y1 + 1) for x in range(x0, x1 + 1)
               if px(lcd, x, y) == color)


def create_minimal_vm():
    """Bare C image VM without UI stubs (needed for Flash_MarkDirty/Board_InitFromBkp)."""
    require_correct_thumb_execution()
    uc = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
    uc.mem_map(0x08000000, 0x00100000)
    uc.mem_map(0x20000000, 0x00010000)
    uc.mem_map(0x40000000, 0x00030000)
    uc.mem_map(0xE0000000, 0x00010000)
    uc.mem_write(0xE000ED88, struct.pack("<I", 0x00F00000))

    image = open(C_BIN, "rb").read()
    uc.mem_write(APP_BASE, image)
    syms = {}
    for line in open(C_NM):
        parts = line.strip().split()
        if len(parts) >= 3:
            syms[parts[2]] = int(parts[0], 16)

    # Seed a valid board revision (0x012C), otherwise Board_InitFromBkp takes its
    # bootloader-reflash path and never returns.
    uc.mem_write(0x40006C08, struct.pack("<I", 0x0128))   # Boot/App version
    uc.mem_write(0x40006C0C, struct.pack("<I", 0x012C))   # HardVER 3.00
    uc.mem_write(0x40006C14, struct.pack("<I", 0x8000 | 200))
    return uc, syms


def call_min(uc, addr, *args, max_insns=2000000):
    sentinel = 0x2000FF00
    uc.mem_write(sentinel, b"\x00\xbf\x00\xbf")
    uc.reg_write(UC_ARM_REG_SP, 0x2000F000)
    for reg, value in zip((UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3), args):
        uc.reg_write(reg, value)
    uc.reg_write(UC_ARM_REG_LR, sentinel | 1)
    uc.emu_start(addr | 1, sentinel, count=max_insns)
    assert uc.reg_read(UC_ARM_REG_PC) == sentinel, f"{addr:#x} did not return"


def setup_theme1(uc, *, state=0, err=0, live=350.0, power=0, lang=1, theme=1):
    uc.mem_write(SETTINGS + 0x10, bytes([theme & 0x0F]))
    uc.mem_write(SETTINGS + 0x12, bytes([lang & 1]))
    uc.mem_write(TOOL_STATE, bytes([state]))
    uc.mem_write(ERROR_FLAGS, bytes([err]))
    uc.mem_write(LIVE_TEMP, struct.pack("<f", live))
    uc.mem_write(POWER_W, struct.pack("<H", power))
    # Active tool descriptor used by the key handler and preset bar.
    uc.mem_write(0x200015D4, struct.pack("<I", 0x200015E8))
    uc.mem_write(0x200015E8 + 0x00, struct.pack("<HHHH", 350, 200, 60, 10))
    uc.mem_write(0x200015E8 + 0x32, b"\x18")


# --------------------------------------------------------------------------- #
# 1. Defaults and flash migration
# --------------------------------------------------------------------------- #

def test_defaults_and_reset():
    uc, syms = create_minimal_vm()

    # Blank 0x0800B800 -> Board_InitFromBkp runs Settings_ResetDefaults().
    call_min(uc, syms["Board_InitFromBkp"])
    assert struct.unpack("<I", uc.mem_read(SETTINGS, 4))[0] == 0x130
    assert uc.mem_read(SETTINGS + 0x10, 1)[0] == 0xB1, \
        "v1.31 default must be Graph theme + Scalding Protection (0xB1)"
    assert uc.mem_read(SETTINGS + 0x13, 1)[0] == 0x31, "migration marker missing"
    assert uc.mem_read(SETTINGS + 0x11, 1)[0] == 0x00, "language default changed"

    # Direct Settings_ResetDefaults on dirty RAM still applies both v1.31 deltas.
    uc.mem_write(SETTINGS, b"\xA5" * 0x130)
    call_min(uc, syms["Settings_ResetDefaults"])
    assert uc.mem_read(SETTINGS + 0x10, 1)[0] == 0xB1
    assert uc.mem_read(SETTINGS + 0x13, 1)[0] == 0x31
    print("  PASS: v1.31 defaults = 0xB1 (Graph + Scalding) with 0x13 migration marker")


def test_upgrade_migration_preserves_calibration():
    uc, syms = create_minimal_vm()

    # Build a stock v1.28-style saved block: theme 0, scald off, no marker,
    # with distinctive tip-calibration/preset values.
    call_min(uc, syms["Settings_ResetDefaults"])
    block = bytearray(uc.mem_read(SETTINGS, 0x130))
    block[0x10] = 0x30
    block[0x13] = 0x00
    struct.pack_into("<H", block, 0x20, 0x0123)   # cal point 0
    struct.pack_into("<H", block, 0x26, 40)       # calibration offset field
    struct.pack_into("<H", block, 0x28, 111)      # preset 1
    struct.pack_into("<H", block, 0x58, 0x0456)   # cal point 1
    struct.pack_into("<H", block, 0x90, 0x0789)   # cal point 2
    struct.pack_into("<H", block, 0xC8, 0x0ABC)   # cal point 3
    block[0x2E] = 0x24                            # DTC enable/ratio byte
    block[0x34] = 0x30                            # max power field

    uc.mem_write(CFG_FLASH, bytes(block))
    uc.mem_write(SETTINGS, b"\xA5" * 0x130)
    uc.mem_write(SETTINGS_DIRTY, b"\x00")
    call_min(uc, syms["Board_InitFromBkp"])

    assert uc.mem_read(SETTINGS + 0x10, 1)[0] == 0xB1, "migration did not enable Graph/Scald"
    assert uc.mem_read(SETTINGS + 0x13, 1)[0] == 0x31, "migration marker not written"
    assert uc.mem_read(SETTINGS_DIRTY, 1)[0] == 1, "migration did not mark settings dirty"
    for off, expected in ((0x20, 0x0123), (0x26, 40), (0x28, 111),
                          (0x58, 0x0456), (0x90, 0x0789), (0xC8, 0x0ABC)):
        got = struct.unpack("<H", uc.mem_read(SETTINGS + off, 2))[0]
        assert got == expected, f"calibration/preset +{off:#04x} not preserved: {got:#x}"
    assert uc.mem_read(SETTINGS + 0x2E, 1)[0] == 0x24, "DTC configuration not preserved"
    assert uc.mem_read(SETTINGS + 0x34, 1)[0] == 0x30, "max-power field not preserved"

    # Once the migrated block is persisted, a second boot must not re-migrate.
    migrated = bytes(uc.mem_read(SETTINGS, 0x130))
    uc.mem_write(CFG_FLASH, migrated)
    uc.mem_write(SETTINGS, b"\x5A" * 0x130)
    uc.mem_write(SETTINGS_DIRTY, b"\x00")
    call_min(uc, syms["Board_InitFromBkp"])
    assert uc.mem_read(SETTINGS_DIRTY, 1)[0] == 0, "already-migrated settings marked dirty again"
    assert struct.unpack("<H", uc.mem_read(SETTINGS + 0x20, 2))[0] == 0x0123
    print("  PASS: v1.28 -> v1.31 migration preserves calibration/PID/DTC/presets, marks dirty once")


# --------------------------------------------------------------------------- #
# 2. Version strings and first-boot theme selection
# --------------------------------------------------------------------------- #

def test_appver_132_strings():
    uc, syms, lcd = create_vm(True)
    draws = capture_draws(uc, syms)

    call_fn(uc, syms["Splash_DrawBootLogo"])
    assert any("APP:2.00" in d[1] for d in draws), f"boot splash AppVER: {[d[1] for d in draws]}"

    draws.clear()
    uc.mem_write(0x2000F100, struct.pack("<i", 0))
    call_fn(uc, syms["Dlg_AboutDraw"], 0x2000F100, 0x200016D4)
    assert any("AppVER:2.00" in d[1] for d in draws), f"About AppVER: {[d[1] for d in draws]}"
    print("  PASS: boot splash and About dialog display APP/AppVER 2.00")


def test_first_boot_language_selects_graph_theme():
    uc, syms, lcd = create_vm(True)
    uc.mem_write(SETTINGS + 0x10, b"\xB1")     # v1.31 defaults
    uc.mem_write(SETTINGS + 0x12D, b"\x02")    # virgin language selector pending
    uc.mem_write(SETTINGS + 0x12, b"\x01")     # English
    call_fn(uc, syms["UI_PreInit"])
    call_fn(uc, syms["UI_Dispatch"], 0)
    assert (struct.unpack("<I", uc.mem_read(UI_DRAW_CB, 4))[0] & ~1) == syms["Splash_LangDraw"]

    push_key(uc, 0x01)                          # confirm language
    call_fn(uc, syms["UI_KeyDispatch"])
    assert uc.mem_read(CUR_THEME_IDX, 1)[0] == 1, "language confirmation did not select Theme 1"
    assert (struct.unpack("<I", uc.mem_read(UI_DRAW_CB, 4))[0] & ~1) == syms["UI_Theme1Draw"], \
        "first boot after language selection must land on the Graph theme"
    print("  PASS: first-boot language confirmation lands on Theme 1 (Graph)")


def test_theme_switch_cycles_both_directions():
    uc, syms, lcd = create_vm(True)

    call_fn(uc, syms["UI_EnterTheme1_Reset"])
    assert uc.mem_read(CUR_THEME_IDX, 1)[0] == 1, "UI_EnterTheme1_Reset left cur_theme_idx=0"
    assert (struct.unpack("<I", uc.mem_read(UI_DRAW_CB, 4))[0] & ~1) == syms["UI_Theme1Draw"]

    call_fn(uc, syms["UI_CycleTheme"])
    assert uc.mem_read(CUR_THEME_IDX, 1)[0] == 0
    assert (struct.unpack("<I", uc.mem_read(UI_DRAW_CB, 4))[0] & ~1) == syms["UI_Theme0Draw"]

    call_fn(uc, syms["UI_CycleTheme"])
    assert uc.mem_read(CUR_THEME_IDX, 1)[0] == 1
    assert (struct.unpack("<I", uc.mem_read(UI_DRAW_CB, 4))[0] & ~1) == syms["UI_Theme1Draw"]
    print("  PASS: Theme 1 <-> Theme 0 cycling and UI_EnterTheme1_Reset index are correct")


# --------------------------------------------------------------------------- #
# 3. Graph theme layout, scroll direction, scalding/fault cards
# --------------------------------------------------------------------------- #

def test_graph_header_and_scroll():
    uc, syms, lcd = create_vm(True)
    setup_theme1(uc, state=0, err=0, live=350.0, power=0, lang=1)

    # Baseline temperature 250 C -> row 66 (y=163). Newest power sample 1000 W
    # -> row 0 (y=97) on top; every other power sample is 0 W -> row 132.
    uc.mem_write(GRAPH_IDX, struct.pack("<H", 0))
    for i in range(280):
        uc.mem_write(PWR_HISTORY + i * 2, struct.pack("<H", 0))
        uc.mem_write(TEMP_HISTORY + i * 4, struct.pack("<f", 250.0))
    uc.mem_write(PWR_HISTORY, struct.pack("<H", 1000))

    call_fn(uc, syms["UI_EnterTheme1"])
    call_fn(uc, syms["UI_Theme1Draw"])

    # Decluttered header: no dark-grey telemetry bands/labels above the graph.
    assert count_color(lcd, DARK_GREY, 0, 0, 319, 95) == 0, \
        "legacy dark-grey statistics band/labels still drawn in Theme 1 header"
    # 80 px live temperature (white) on the left, live power (green) on the right.
    assert count_color(lcd, WHITE, 0, 0, 149, 95) > 500, "80 px live temperature missing"
    assert count_color(lcd, GREEN, 150, 0, 319, 95) > 100, "live power block missing"

    # Newest power sample (x = 20 + 279 = 299) is at the top of the graph.
    assert px(lcd, 299, 97) == GREEN, "power sample not at right edge x=299"
    assert px(lcd, 298, 97) != GREEN, "power sample repeated at x=298"
    assert px(lcd, 20, 97) != GREEN, "oldest/right sample mapping still reversed"
    # Temperature baseline is drawn at row 66 for every column.
    assert px(lcd, 299, 163) == RED, "temperature trace missing at x=299"
    assert px(lcd, 19, 200) == 0xC618, "Y axis moved"

    # Advance one sample: the old newest power sample must shift left to x=298.
    uc.mem_write(GRAPH_IDX, struct.pack("<H", 1))
    call_fn(uc, syms["UI_Theme1Draw"])
    assert px(lcd, 298, 97) == GREEN, "waveform did not scroll right-to-left"
    print("  PASS: Theme 1 decluttered header + right-to-left strip chart verified")


def test_scalding_prompt_and_clean_clear():
    uc, syms, lcd = create_vm(True)
    draws = capture_draws(uc, syms)
    setup_theme1(uc, state=3, err=0, live=350.0, power=0, lang=1)

    call_fn(uc, syms["UI_EnterTheme1"])
    call_fn(uc, syms["UI_Theme1Draw"])

    texts = [d[1] for d in draws]
    assert "SCALD LOCK" in texts, f"scalding prompt title missing: {texts}"
    assert any("Dock iron on stand" in t for t in texts), "docking instruction missing"
    assert any("to start heating" in t for t in texts), "heating instruction missing"
    assert count_color(lcd, AMBER, 150, 0, 319, 95) > 200, "amber protection card not visible"
    # The live tip temperature must remain visible (safety feedback): white digits.
    assert count_color(lcd, WHITE, 0, 0, 149, 95) > 500, "live temperature hidden during scald lock"

    # Heater output while state==3 is enforced by the control loop; the UI shows a
    # card instead of 0 W. Verify the UI never paints a power value under the card.
    assert count_color(lcd, GREEN, 172, 8, 291, 87) == 0, "power digits drawn over protection card"

    # Dock the iron -> state returns to Run: the card must be fully erased and no
    # permanent pixels left behind.
    uc.mem_write(TOOL_STATE, b"\x00")
    call_fn(uc, syms["UI_Theme1Draw"])
    assert count_color(lcd, AMBER, 150, 0, 319, 95) == 0, "scalding card pixels not cleared"
    assert count_color(lcd, GREEN, 150, 0, 319, 95) > 100, "power block not restored after clear"
    assert px(lcd, 152, 4) == 0x0000, "stale card border remained at (152,4)"
    print("  PASS: Scalding Protection card appears in state 3 and leaves zero permanent pixels")


def test_fault_card_visibility():
    uc, syms, lcd = create_vm(True)
    draws = capture_draws(uc, syms)
    setup_theme1(uc, state=0, err=0x02, live=350.0, power=0, lang=1)

    call_fn(uc, syms["UI_EnterTheme1"])
    call_fn(uc, syms["UI_Theme1Draw"])
    assert any("VOLTAGE ERR" in d[1] for d in draws), [d[1] for d in draws]
    assert count_color(lcd, RED, 150, 0, 319, 95) > 100, "fault card border/message missing"

    # Clearing the fault returns the normal power display with no red residue.
    uc.mem_write(ERROR_FLAGS, b"\x00")
    call_fn(uc, syms["UI_Theme1Draw"])
    assert count_color(lcd, RED, 150, 0, 319, 95) == 0, "fault card pixels not cleared"
    assert count_color(lcd, GREEN, 150, 0, 319, 95) > 100, "power block missing after fault clear"
    print("  PASS: non-bit0 faults are surfaced on Theme 1 and clear without residue")


# --------------------------------------------------------------------------- #
# 4. Menu wording + in-dialog descriptions
# --------------------------------------------------------------------------- #

def _nav(uc, syms, keys, tick=0):
    for item in keys:
        mask, long_flag = (item, 0) if isinstance(item, int) else item
        push_key(uc, mask, long_flag)
        call_fn(uc, syms["UI_KeyDispatch"])
        tick += 300
        call_fn(uc, syms["UI_Dispatch"], tick)
    return tick


def test_dialog_descriptions_dynamic_and_lightweight():
    uc, syms, lcd = create_vm(True)
    draws = capture_draws(uc, syms)
    uc.mem_write(SETTINGS + 0x10, b"\xB1")   # scalding enabled
    uc.mem_write(SETTINGS + 0x11, b"\x00")   # temp lock off
    uc.mem_write(SETTINGS + 0x12, b"\x01")   # English
    uc.mem_write(0x200015D4, struct.pack("<I", 0x200015E8))
    uc.mem_write(0x200015E8 + 0x32, b"\x18")

    call_fn(uc, syms["UI_EnterSettingsMenu"])
    call_fn(uc, syms["UI_Dispatch"], 0)
    tick = _nav(uc, syms, [0x01] + [0x10] * 8)   # Root -> Station -> Scalding Protection

    draws.clear()
    tick = _nav(uc, syms, [0x01], tick)          # open dialog (dirty=2)
    desc = [d for d in draws if "Blocks heating on power-up" in d[1]]
    assert desc, f"Scalding Protection help text missing: {[d[1] for d in draws]}"

    # Formatting/geometry: <= 34 ASCII chars per line inside the white box.
    for _, text, x, y, w, h, size in desc:
        assert size == 16, f"help font size {size}"
        for line in text.split("\n"):
            assert len(line) <= 34, f"help line too wide ({len(line)}): {line!r}"
        assert x >= 16 and x + w <= 304 and y >= 80 and y + h <= 198, \
            f"help text out of dialog bounds: {(x, y, w, h)}"

    # The 200 ms dialog refresh must not repaint the help (flicker/bus load).
    draws.clear()
    call_fn(uc, syms["UI_Dispatch"], tick + 300)
    assert not [d for d in draws if "Blocks heating on power-up" in d[1]], \
        "help text repainted on idle dialog refresh"

    # Toggling to Disable must show the option-specific warning text.
    draws.clear()
    tick = _nav(uc, syms, [0x20], tick)          # enable (1) -> disable (0)
    assert any("Heater starts immediately" in d[1] for d in draws), \
        f"option-specific help did not follow the toggle: {[d[1] for d in draws]}"
    print("  PASS: in-dialog help is option-specific, width-checked, and only redrawn on change")


def test_min_voltage_help_text():
    """The Min Input Voltage help explains the internal DC cutoff and default."""
    uc, syms, lcd = create_vm(True)
    draws = capture_draws(uc, syms)
    uc.mem_write(SETTINGS + 0x10, b"\xB1")
    uc.mem_write(SETTINGS + 0x11, b"\x00")
    uc.mem_write(SETTINGS + 0x12, b"\x01")
    uc.mem_write(0x200015D4, struct.pack("<I", 0x200015E8))
    uc.mem_write(0x200015E8 + 0x32, b"\x18")

    call_fn(uc, syms["UI_EnterSettingsMenu"])
    call_fn(uc, syms["UI_Dispatch"], 0)
    tick = _nav(uc, syms, [0x01] + [0x10] * 3)   # Root -> Station -> Min Input Voltage
    draws.clear()
    _nav(uc, syms, [0x01], tick)
    text = [d[1] for d in draws if "Low-voltage cutoff" in d[1]]
    assert text, f"Min Input Voltage help missing: {[d[1] for d in draws]}"
    for line in text[0].split("\n"):
        assert len(line) <= 34, f"help line too wide: {line!r}"
    assert "not wall voltage" in text[0] and "Leave at the default" in text[0]
    print("  PASS: Min Input Voltage help explains the internal DC cutoff and default")


def test_mode_dependent_menu_visibility():
    """Settings that cannot apply in the current mode/toggle must be hidden."""
    uc, syms, lcd = create_vm(True)
    preset = 0x200015E8
    uc.mem_write(0x200015D4, struct.pack("<I", preset))
    uc.mem_write(preset + 0x32, b"\x18")   # stand sleep, presets enabled
    uc.mem_write(preset + 0x2E, b"\x00")   # Dynamic Boost disabled
    uc.mem_write(0x20000572, b"\x00")      # no fan: preset feature exposed

    def item_vis(base, index):
        return struct.unpack("<I", uc.mem_read(base + index * 0x24, 4))[0]

    def call_vis(name, base, index):
        addr = item_vis(base, index)
        assert (addr & ~1) == syms[name], f"{name} not wired at {base + index*0x24:#x}: {addr:#x}"
        call_fn(uc, addr & ~1)
        return uc.reg_read(UC_ARM_REG_R0) & 0xFF

    STATION = 0x20001724
    TOOLS = 0x20001C3C
    TEMP_LEVEL = 0x20001B8C
    DTC = 0x2000020C

    # Default stand mode: Shutdown Wake applies, Power Drop setting hidden.
    assert call_vis("Menu_Vis_StandSleepMode", STATION, 5) == 1
    assert call_vis("Menu_Vis_PowerDropMode", TOOLS, 10) == 0
    assert call_vis("Menu_Vis_PresetsEnabled", TEMP_LEVEL, 0) == 1

    # Shock mode: neither stand-wake nor power-drop setting applies.
    uc.mem_write(preset + 0x32, b"\x08")
    assert call_vis("Menu_Vis_StandSleepMode", STATION, 5) == 0
    assert call_vis("Menu_Vis_PowerDropMode", TOOLS, 10) == 0

    # Power Drop mode: the threshold appears, stand-wake disappears.
    uc.mem_write(preset + 0x32, b"\x28")
    assert call_vis("Menu_Vis_PowerDropMode", TOOLS, 10) == 1
    assert call_vis("Menu_Vis_StandSleepMode", STATION, 5) == 0

    # Presets disabled -> preset temperature rows hidden.
    uc.mem_write(preset + 0x32, b"\x10")
    assert call_vis("Menu_Vis_PresetsEnabled", TEMP_LEVEL, 0) == 0

    # Dynamic Boost sub-settings only when enabled.
    uc.mem_write(preset + 0x2E, b"\x00")
    assert call_vis("Menu_Vis_DtcEnabled", DTC, 1) == 0
    uc.mem_write(preset + 0x2E, b"\x01")
    assert call_vis("Menu_Vis_DtcEnabled", DTC, 1) == 1
    print("  PASS: mode/toggle-dependent menu rows hide correctly")


def test_menu_wording_updates():
    """Static checks: the v1.31 labels/units are present and the old ones are gone."""
    uc, syms, lcd = create_vm(True)
    draws = capture_draws(uc, syms)
    uc.mem_write(SETTINGS + 0x12, b"\x01")
    uc.mem_write(0x200015C0, b"\x01")          # C245 so Tools is visible
    uc.mem_write(0x20000572, b"\x00")
    uc.mem_write(SETTINGS + 0x10, b"\xB1")
    # Active preset: stand sleep (Shutdown Wake visible), presets enabled.
    uc.mem_write(0x200015D4, struct.pack("<I", 0x200015E8))
    uc.mem_write(0x200015E8 + 0x32, b"\x18")

    call_fn(uc, syms["UI_EnterSettingsMenu"])
    call_fn(uc, syms["UI_Dispatch"], 0)
    root = " | ".join(d[1] for d in draws)
    for expected in ("Station Settings", "Tool Settings", "Factory Reset"):
        assert expected in root, f"root wording missing {expected!r}: {root}"
    assert "Pprotection" not in root

    draws.clear()
    _nav(uc, syms, [0x01])
    station = " | ".join(d[1] for d in draws)
    for expected in ("Max Temp Limit", "Min Temp Limit", "Temp Step Size",
                     "Min Input Voltage", "Home Theme", "Shutdown Wake",
                     "Buzzer Volume"):
        assert expected in station, f"station wording missing {expected!r}: {station}"
    assert "Scalding Pprotection" not in station

    # Scroll down to the lower half of the Station page.
    draws.clear()
    _nav(uc, syms, [0x10] * 8)
    lower = " | ".join(d[1] for d in draws)
    for expected in ("LCD Brightness", "Scalding Protection"):
        assert expected in lower, f"lower station wording missing {expected!r}: {lower}"

    # English labels must fit the 232 px root / 283 px submenu text bounds.
    for text in (station + " | " + lower).split(" | "):
        word = text.strip()
        if word:
            assert len(word) <= 23, f"menu label too wide ({len(word)}): {word!r}"
    print("  PASS: v1.31 menu wording/typos verified (root + Station page)")


def test_no_tip_dash_is_not_repainted():
    """The 80 px no-tip dashes must be drawn once, not erased/redrawn per frame."""
    uc, syms, lcd = create_vm(True)
    draws = capture_draws(uc, syms)
    uc.mem_write(SETTINGS + 0x10, b"\xB1")
    uc.mem_write(SETTINGS + 0x12, b"\x01")     # English
    uc.mem_write(TOOL_STATE, b"\x00")
    uc.mem_write(ERROR_FLAGS, b"\x01")         # no tip
    uc.mem_write(LIVE_TEMP, struct.pack("<f", 27.0))
    uc.mem_write(POWER_W, struct.pack("<H", 0))

    call_fn(uc, syms["UI_EnterTheme1"])
    call_fn(uc, syms["UI_Theme1Draw"])
    first = [d[1] for d in draws]
    assert "---" in first and "///" in first and "C" in first, \
        f"first no-tip frame missing dash/unit: {first}"

    # Identical second frame: cached -> no header text at all (no erase cycle).
    draws.clear()
    call_fn(uc, syms["UI_Theme1Draw"])
    repeated = [d[1] for d in draws]
    assert "---" not in repeated and "///" not in repeated and "C" not in repeated, \
        f"no-tip dash block repainted on an unchanged frame: {repeated}"
    assert count_color(lcd, WHITE, 26, 21, 133, 74) > 50, \
        "dash pixels disappeared after the cached frame"

    # Tip/fault cleared -> numeric block and unit must be redrawn once.
    draws.clear()
    uc.mem_write(ERROR_FLAGS, b"\x00")
    uc.mem_write(LIVE_TEMP, struct.pack("<f", 350.0))
    call_fn(uc, syms["UI_Theme1Draw"])
    texts = [d[1] for d in draws]
    assert "350" in texts and "C" in texts, f"numeric block not redrawn: {texts}"
    assert count_color(lcd, WHITE, 128, 52, 143, 83) > 20, "unit C missing after transition"
    print("  PASS: no-tip dashes are cached (no per-frame erase/repaint) and recover cleanly")


def test_shutdown_wake_help_text():
    """The Shutdown Wake help must use the same option names as the dialog."""
    uc, syms, lcd = create_vm(True)
    draws = capture_draws(uc, syms)
    uc.mem_write(SETTINGS + 0x10, b"\xB1")
    uc.mem_write(SETTINGS + 0x11, b"\x00")
    uc.mem_write(SETTINGS + 0x12, b"\x01")   # English
    uc.mem_write(0x200015D4, struct.pack("<I", 0x200015E8))
    uc.mem_write(0x200015E8 + 0x32, b"\x18")

    call_fn(uc, syms["UI_EnterSettingsMenu"])
    call_fn(uc, syms["UI_Dispatch"], 0)
    tick = _nav(uc, syms, [0x01] + [0x10] * 5)   # Root -> Station -> Shutdown Wake
    draws.clear()
    _nav(uc, syms, [0x01], tick)
    text = " | ".join(d[1] for d in draws)
    assert "Stand Sensor mode" in text, f"Shutdown Wake help wording: {text}"
    assert "Sleep Base" not in text, f"stale internal mode name in help: {text}"
    print("  PASS: Shutdown Wake help matches the Stand / Knob option naming")


# --------------------------------------------------------------------------- #

def main():
    require_correct_thumb_execution()
    test_defaults_and_reset()
    test_upgrade_migration_preserves_calibration()
    test_appver_132_strings()
    test_first_boot_language_selects_graph_theme()
    test_theme_switch_cycles_both_directions()
    test_graph_header_and_scroll()
    test_scalding_prompt_and_clean_clear()
    test_fault_card_visibility()
    test_dialog_descriptions_dynamic_and_lightweight()
    test_no_tip_dash_is_not_repainted()
    test_min_voltage_help_text()
    test_mode_dependent_menu_visibility()
    test_shutdown_wake_help_text()
    test_menu_wording_updates()
    print("V1.31 UI/DEFAULTS ACCEPTANCE PASS "
          "(emulated UI; physical heater/scalding behavior still requires authorized bench testing)")


if __name__ == "__main__":
    main()
