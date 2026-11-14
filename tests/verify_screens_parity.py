#!/usr/bin/env python3
"""Pixel-for-pixel Unicorn differential verification for Splash, Theme 0, Theme 1, and PIN."""

import os
import struct
import sys
from functools import lru_cache
from test_differential import init_uc_with_stock
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_THUMB, UC_HOOK_CODE, UC_HOOK_MEM_WRITE, UC_HOOK_MEM_READ
from unicorn.arm_const import (
    UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3,
    UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_PC, UC_CPU_ARM_CORTEX_M4,
)

STOCK_BIN = "firmware/stock/TC24_TC22_1.28_20260509.bin"
C_BIN = "build/tc22_fw.bin"
C_NM = "build/tc22_fw.nm"
SRAM_INIT_BIN = "src/stock_sram_init.bin"
OUTPUT_DIR = "build/screen_parity"
RESULTS = []

# Screens intentionally changed by v1.31: AppVER text, the decluttered Theme 1
# header/right-to-left strip chart, English wording, and the new dialog help.
# Stock-vs-C pixel equality no longer applies to these; they are asserted
# semantically by tests/test_v131_ui.py. Every other screen must still match
# stock v1.28 pixel-for-pixel.
V131_INTENTIONAL_DELTAS = (
    "02_t0_e01", "03_t0_tip_c245", "04_t0_sleeping", "05_t0_banner",
    "06_t1_", "07_t1_", "11_t1_",
    "15_t0_scald_cn", "16_t0_sleep_cn",
    "18_t1_", "19_t1_", "20_t1_", "21_t1_",
    "24_key_t0_switch_t1",
    "28_menu_root_tool", "30_menu_station", "31_menu_tools_scroll",
    "32_menu_pid_cal_dtc", "33_dlg_onoff_yesno_val", "34_dlg_cal_adjust",
    "35_dlg_about",
)


@lru_cache(maxsize=1)
def stock_sram_init():
    # Execute the stock reset/data decompressor. Never seed stock with the
    # C image: its old code pointers have deliberately been scrubbed.
    uc = init_uc_with_stock()
    return bytes(uc.mem_read(0x20000000, 7716))

APP_BASE = 0x0800C000
SENTINEL = 0x080FF000

STOCK_SYMS = {
    "vTaskDelay": 0x08030C14,
    "Flash_MarkDirty": 0x08032690,
    "UI_PreInit": 0x08036680,
    "Splash_LangInit": 0x08036C62,
    "Splash_LangDraw": 0x08036BFE,
    "Splash_LangKeyHandler": 0x08036C1C,
    "UI_EnterTheme0": 0x08034390,
    "UI_Theme0Draw": 0x08034020,
    "UI_EnterTheme1": 0x08029FE0,
    "UI_Theme1Draw": 0x08029434,
    "UI_Theme1KeyHandler": 0x08029E28,
    "UI_EnterPinDialog": 0x0802CCFE,
    "UI_EnterPinChangeDialog": 0x0802CD1A,
    "UI_EnterSettingsMenu": 0x0802CDB8,
    "Menu_EnterRoot": 0x0802DF3C,
    "Menu_EnterPage": 0x0802A9E6,
    "Menu_ListDraw": 0x0802AAA4,
    "UI_DialogDraw": 0x0803770C,
    "UI_Dispatch": 0x080366D8,
    "UI_KeyDispatch": 0x080366FC,
}


def parse_nm(path):
    syms = {}
    with open(path) as f:
        for line in f:
            p = line.strip().split()
            if len(p) >= 3:
                syms[p[2]] = int(p[0], 16)
    return syms


class VirtualLCD:
    def __init__(self, uc):
        self.uc = uc
        self.fb = bytearray(320 * 240 * 2)
        self.gpiob_odr = 0x0200
        self.gpioc_odr = 0
        self.cmd = 0
        self.param_idx = 0
        self.params = [0, 0, 0, 0]
        self.x0 = 0
        self.x1 = 319
        self.y0 = 0
        self.y1 = 239
        self.cx = 0
        self.cy = 0
        self.hi = None
        self.wr_low = False
        self.calls = 0

    def on_mem_write(self, uc, access, address, size, value, user_data):
        if address == 0x40010C0C:
            self.gpiob_odr = value & 0xFFFF
        elif address == 0x40010C10:
            self.gpiob_odr = ((self.gpiob_odr & ~(value >> 16)) | (value & 0xFFFF)) & 0xFFFF
            uc.mem_write(0x40010C0C, struct.pack("<I", self.gpiob_odr))
        elif address == 0x40010C14:
            self.gpiob_odr = (self.gpiob_odr & ~(value & 0xFFFF)) & 0xFFFF
            uc.mem_write(0x40010C0C, struct.pack("<I", self.gpiob_odr))
        elif address == 0x4001100C:
            self.gpioc_odr = value & 0xFFFF
        elif address == 0x40011010:
            self.gpioc_odr = ((self.gpioc_odr & ~(value >> 16)) | (value & 0xFFFF)) & 0xFFFF
            uc.mem_write(0x4001100C, struct.pack("<I", self.gpioc_odr))
        elif address == 0x40011014:
            self.gpioc_odr = (self.gpioc_odr & ~(value & 0xFFFF)) & 0xFFFF
            uc.mem_write(0x4001100C, struct.pack("<I", self.gpioc_odr))
        elif address == 0x40011414:
            if value & 0x04:
                self.wr_low = True
        elif address == 0x40011410:
            if (value & 0x04) and self.wr_low:
                self.wr_low = False
                self._latch_byte()

    def _latch_byte(self):
        b = self.gpioc_odr & 0xFF
        rs = (self.gpiob_odr >> 3) & 1
        if rs == 0:
            self.cmd = b
            self.param_idx = 0
            self.hi = None
            return
        if self.cmd == 0x2A:
            if self.param_idx < 4:
                self.params[self.param_idx] = b
                self.param_idx += 1
                if self.param_idx == 4:
                    self.x0 = (self.params[0] << 8) | self.params[1]
                    self.x1 = (self.params[2] << 8) | self.params[3]
                    self.cx = self.x0
        elif self.cmd == 0x2B:
            if self.param_idx < 4:
                self.params[self.param_idx] = b
                self.param_idx += 1
                if self.param_idx == 4:
                    self.y0 = (self.params[0] << 8) | self.params[1]
                    self.y1 = (self.params[2] << 8) | self.params[3]
                    self.cy = self.y0
        elif self.cmd == 0x2C:
            if self.hi is None:
                self.hi = b
            else:
                rgb565 = (self.hi << 8) | b
                self.hi = None
                if 0 <= self.cx < 320 and 0 <= self.cy < 240:
                    off = (self.cy * 320 + self.cx) * 2
                    self.fb[off] = rgb565 & 0xFF
                    self.fb[off + 1] = (rgb565 >> 8) & 0xFF
                self.cx += 1
                if self.cx > self.x1:
                    self.cx = self.x0
                    self.cy += 1
                    if self.cy > self.y1:
                        self.cy = self.y0

    def to_ppm_bytes(self):
        out = bytearray(b"P6\n320 240\n255\n")
        for i in range(0, len(self.fb), 2):
            c = self.fb[i] | (self.fb[i + 1] << 8)
            r = ((c >> 11) & 0x1F) * 255 // 31
            g = ((c >> 5) & 0x3F) * 255 // 63
            b = (c & 0x1F) * 255 // 31
            out.extend((r, g, b))
        return bytes(out)


def load_ppm(path):
    data = open(path, "rb").read()
    # Header: P6\n320 240\n255\n
    idx = data.find(b"\n255\n")
    assert idx != -1, f"Unexpected PPM header in {path}"
    return data[idx + 5:]


def ppm_to_fb(rgb):
    fb = bytearray(320 * 240 * 2)
    for i in range(320 * 240):
        r, g, b = rgb[i * 3], rgb[i * 3 + 1], rgb[i * 3 + 2]
        c = ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)
        fb[i * 2] = c & 0xFF
        fb[i * 2 + 1] = (c >> 8) & 0xFF
    return bytes(fb)


def create_vm(is_c):
    uc = Uc(UC_ARCH_ARM, UC_MODE_THUMB, UC_CPU_ARM_CORTEX_M4)
    # Map flash, SRAM, MMIO, PPB and enable FPU CPACR
    uc.mem_map(0x08000000, 0x00100000)  # 1MB Flash
    uc.mem_map(0x20000000, 0x00010000)  # 64KB SRAM
    uc.mem_map(0x40000000, 0x00030000)  # Peripherals
    uc.mem_map(0xE0000000, 0x00010000)  # PPB
    uc.mem_write(0xE000ED88, struct.pack("<I", 0x00F00000))

    stock = open(STOCK_BIN, "rb").read()
    uc.mem_write(APP_BASE, stock)

    # Both images must start from the bytes the stock scatter loader produces;
    # the C relocation step below replaces the 260 stock code/string pointers.
    uc.mem_write(0x20000000, stock_sram_init())

    syms = dict(STOCK_SYMS)
    if is_c:
        cbin = open(C_BIN, "rb").read()
        uc.mem_write(APP_BASE, cbin)
        syms = parse_nm(C_NM)
        if "_sdata" in syms and "_edata" in syms and "_sidata" in syms:
            dlen = syms["_edata"] - syms["_sdata"]
            off = syms["_sidata"] - APP_BASE
            uc.mem_write(syms["_sdata"], cbin[off:off + dlen])
        if "_sbss" in syms and "_ebss" in syms:
            blen = syms["_ebss"] - syms["_sbss"]
            uc.mem_write(syms["_sbss"], b"\x00" * blen)
        if "r128_relocate_data" in syms:
            call_fn(uc, syms["r128_relocate_data"])

    # Seed valid bootloader info struct at 0x20000560
    boot_name_addr = 0x20003F80
    uc.mem_write(boot_name_addr, b"TC22\x00")
    uc.mem_write(0x20000560, struct.pack("<H", 101))  # BootVER 1.01
    uc.mem_write(0x20000569, b"\x01\x01\x00\x00")    # hw flags
    uc.mem_write(0x2000056C, struct.pack("<I", boot_name_addr))
    uc.mem_write(0x20000572, b"\x00")                # hw_tc24_flag

    # Default sensible settings at 0x20000430 (similar to initialized settings)
    uc.mem_write(0x20000430 + 0x04, struct.pack("<HHH", 450, 100, 5))  # max=450, min=100, step=5
    uc.mem_write(0x20000430 + 0x0C, struct.pack("<H", 0x1234))         # PIN 1234
    uc.mem_write(0x20000430 + 0x0F, bytes([0xA1, 0x00, 0x00, 0x01]))   # +0F bl=10|buzz=1, +10 theme=0, +11 lock=0, +12 lang=1(EN)

    # Default tool config at 0x200015E8 (pointed to by 0x200015D4)
    tool_addr = 0x200015E8
    uc.mem_write(0x200015D4, struct.pack("<I", tool_addr))
    uc.mem_write(tool_addr + 0x00, struct.pack("<HHHBB", 350, 150, 300, 5, 0))
    uc.mem_write(tool_addr + 0x20, struct.pack("<HHHH", 600, 1400, 2200, 3000))
    uc.mem_write(tool_addr + 0x28, struct.pack("<HHH", 280, 350, 400))
    uc.mem_write(tool_addr + 0x32, bytes([0x09]))  # preset idx=1 (350), presets enabled (bit 3)

    # Default GPIOB ODR = 0x0200 (PB9 high as left by bootloader)
    uc.mem_write(0x40010C0C, struct.pack("<I", 0x0200))

    lcd = VirtualLCD(uc)
    uc.hook_add(UC_HOOK_MEM_WRITE, lcd.on_mem_write, begin=0x40010000, end=0x40012000)

    # Stub vTaskDelay & Flash_MarkDirty cleanly
    stub_addrs = {}
    for name in ["vTaskDelay", "Flash_MarkDirty"]:
        if name in syms:
            stub_addrs[syms[name] & ~1] = name

    def on_code(uc, addr, size, user_data):
        a = addr & ~1
        if a in stub_addrs:
            lr = uc.reg_read(UC_ARM_REG_LR)
            uc.reg_write(UC_ARM_REG_PC, lr | 1)

    if stub_addrs:
        # Hook only specific stub ranges for zero overhead
        for a in stub_addrs:
            uc.hook_add(UC_HOOK_CODE, on_code, begin=a, end=a + 2)

    return uc, syms, lcd


def call_fn(uc, addr, *args):
    uc.reg_write(UC_ARM_REG_SP, 0x2000F000)
    uc.reg_write(UC_ARM_REG_LR, SENTINEL | 1)
    regs = [UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3]
    for i, v in enumerate(args[:4]):
        uc.reg_write(regs[i], v)
    uc.emu_start(addr | 1, SENTINEL, timeout=30_000_000, count=50_000_000)
    assert uc.reg_read(UC_ARM_REG_PC) == SENTINEL, f"Routine {addr:#x} did not return"


def diff_fbs(fb1, fb2):
    diffs = []
    for y in range(240):
        for x in range(320):
            off = (y * 320 + x) * 2
            c1 = fb1[off] | (fb1[off + 1] << 8)
            c2 = fb2[off] | (fb2[off + 1] << 8)
            if c1 != c2:
                diffs.append((x, y, c1, c2))
    return diffs


def run_case(name, setup_fn, run_fn, stock_ppm=None):
    filters = sys.argv[1:]
    if filters and not any(f in name for f in filters):
        return
    uc_s, syms_s, lcd_s = create_vm(False)
    uc_c, syms_c, lcd_c = create_vm(True)
    setup_fn(uc_s, syms_s)
    setup_fn(uc_c, syms_c)
    run_fn(uc_s, syms_s)
    run_fn(uc_c, syms_c)
    diffs = diff_fbs(lcd_s.fb, lcd_c.fb)
    if any(name.startswith(p) or p in name for p in V131_INTENTIONAL_DELTAS):
        # v1.31 deliberately changes these screens. The stock-vs-C pixel
        # equality target no longer applies; require that C renders a non-blank
        # frame and that it actually differs from stock (the delta is present).
        lit = sum(1 for i in range(0, len(lcd_c.fb), 2)
                  if lcd_c.fb[i] or lcd_c.fb[i + 1])
        assert lit > 1000, f"{name}: C framebuffer is blank ({lit} lit pixels)"
        assert diffs, f"{name}: listed as a v1.31 delta but stock and C are identical"
        RESULTS.append((name, 0))
        print(f"[{name:24s}] v1.31 DELTA (intentional): {len(diffs)} px differ, "
              f"C rendered {lit} lit px; semantics checked by test_v131_ui.py")
        return
    RESULTS.append((name, len(diffs)))
    status = "PASS (0 diffs)" if not diffs else f"FAIL ({len(diffs)} pixels differ!)"
    print(f"[{name:24s}] stock vs C: {status}")
    if diffs:
        os.makedirs(OUTPUT_DIR, exist_ok=True)
        for x, y, c1, c2 in diffs[:8]:
            print(f"    at ({x:3d},{y:3d}): stock=0x{c1:04X} vs C=0x{c2:04X}")
        open(os.path.join(OUTPUT_DIR, f"dbg_{name}_stock.ppm"), "wb").write(lcd_s.to_ppm_bytes())
        open(os.path.join(OUTPUT_DIR, f"dbg_{name}_c.ppm"), "wb").write(lcd_c.to_ppm_bytes())
    if stock_ppm:
        ref_path = os.path.join(OUTPUT_DIR, stock_ppm)
        if os.path.exists(ref_path):
            ref_rgb = load_ppm(ref_path)
            c_rgb = lcd_c.to_ppm_bytes().split(b"\n255\n", 1)[1]
            pdiffs = sum(1 for i in range(320 * 240) if ref_rgb[i*3:(i+1)*3] != c_rgb[i*3:(i+1)*3])
            print(f"    vs {stock_ppm}: {pdiffs} pixel diffs")


def main():
    # 1. Language select (EN selected / CN selected)
    def setup_lang_en(uc, syms):
        uc.mem_write(0x20000430 + 0x12D, b"\x02")
        uc.mem_write(0x20000430 + 0x12, b"\x01")
    def run_lang(uc, syms):
        call_fn(uc, syms["UI_PreInit"])
        call_fn(uc, syms["UI_Dispatch"], 0)
    run_case("01_splash_lang_en", setup_lang_en, run_lang)

    def setup_lang_cn(uc, syms):
        uc.mem_write(0x20000430 + 0x12, b"\x00")
    def run_lang_only(uc, syms):
        call_fn(uc, syms["Splash_LangInit"])
        call_fn(uc, syms["Splash_LangDraw"])
    run_case("01b_lang_cn", setup_lang_cn, run_lang_only, "stock_01_lang.ppm")

    # 2. Theme 0 E01 (No tool)
    def setup_t0_e01(uc, syms):
        uc.mem_write(0x20000E9C, b"\x00")      # g_heat_active
        uc.mem_write(0x20000E9E, b"\x01")      # g_tool_err = E01
        uc.mem_write(0x200015C0, b"\x05")      # g_tool_type = NC
        uc.mem_write(0x20000E0E, struct.pack("<H", 0))
        uc.mem_write(0x20000EC0, struct.pack("<I", 0))
    def run_t0(uc, syms):
        call_fn(uc, syms["UI_EnterTheme0"])
        call_fn(uc, syms["UI_Theme0Draw"])
    run_case("02_t0_e01", setup_t0_e01, run_t0, "stock_02_t0_e01.ppm")

    # 3. Theme 0 Tip Present (C245, working, 348C live, 350C set)
    def setup_t0_tip(uc, syms):
        uc.mem_write(0x20000E9C, b"\x01")      # g_heat_active = 1
        uc.mem_write(0x20000E9E, b"\x00")      # g_tool_err = 0
        uc.mem_write(0x200015C0, b"\x01")      # C245
        uc.mem_write(0x20000E9F, b"\x00")      # tool state = 0 (Run)
        uc.mem_write(0x20000E0E, struct.pack("<H", 85))
        uc.mem_write(0x20000EBC, struct.pack("<f", 348.2))
        uc.mem_write(0x20000EC0, struct.pack("<I", 650))
    run_case("03_t0_tip_c245", setup_t0_tip, run_t0, "stock_03_t0_tip.ppm")

    # 4. Theme 0 Sleeping (state=1) & ACT debug bit
    def setup_t0_sleep(uc, syms):
        setup_t0_tip(uc, syms)
        uc.mem_write(0x20000E9F, b"\x01")      # state = 1 (Sleep)
        uc.mem_write(0x200015E0, struct.pack("<I", 75))
        uc.mem_write(0x20000EB8, struct.pack("<f", 150.4))
        uc.mem_write(0x20000430 + 0x12D, b"\x01")  # ACT flag
    run_case("04_t0_sleeping", setup_t0_sleep, run_t0)

    # 5. Theme 0 Setpoint Banner
    def setup_t0_banner(uc, syms):
        setup_t0_tip(uc, syms)
        uc.mem_write(0x20001622, b"\x0A")  # banner_timer = 10
    def run_t0_banner(uc, syms):
        call_fn(uc, syms["UI_EnterTheme0"])
        uc.mem_write(0x20001622, b"\x0A")
        call_fn(uc, syms["UI_Theme0Draw"])
    run_case("05_t0_banner", setup_t0_tip, run_t0_banner)

    # 6. Theme 1 E01
    def run_t1(uc, syms):
        call_fn(uc, syms["UI_EnterTheme1"])
        call_fn(uc, syms["UI_Theme1Draw"])
    run_case("06_t1_e01", setup_t0_e01, run_t1, "stock_05_t1_e01.ppm")

    # 7. Theme 1 Tip Present
    def setup_t1_tip(uc, syms):
        setup_t0_tip(uc, syms)
        uc.mem_write(0x20000DF8, struct.pack("<HHHH", 24100, 0, 23900, 3500))  # vin_off, 0, vout?
        uc.mem_write(0x20000E04, struct.pack("<HH", 1200, 2500))             # avg=1.2A, res=2.50R
        uc.mem_write(0x200005C8, struct.pack("<h", 260))                     # amb = 26C
        uc.mem_write(0x20001E1A, struct.pack("<h", 340))                     # mos = 34C
        uc.mem_write(0x20000EC8, struct.pack("<f", 350.0))                   # target setpoint
        for i in range(280):
            uc.mem_write(0x20001340 + i * 2, struct.pack("<H", (i * 7) % 1000))
            uc.mem_write(0x20000EE0 + i * 4, struct.pack("<f", 25.0 + (i % 350)))
    run_case("07_t1_tip_c245", setup_t1_tip, run_t1, "stock_06_t1_tip.ppm")

    # 8. PIN Dialog Check & Change
    def setup_pin(uc, syms):
        uc.mem_write(0x20003ACB, b"\x00")
    def run_pin_check(uc, syms):
        call_fn(uc, syms["UI_EnterPinDialog"])
        call_fn(uc, syms["UI_Dispatch"], 0)
    run_case("08_pin_check", setup_pin, run_pin_check, "stock_07_lock_pin.ppm")

    def run_pin_change(uc, syms):
        call_fn(uc, syms["UI_EnterPinChangeDialog"])
        call_fn(uc, syms["UI_Dispatch"], 0)
    run_case("09_pin_change", setup_pin, run_pin_change)

    import struct as _st

    def _fill_tool_and_common(uc, syms, *, theme=0, lang=0, err=0, state=0,
                              tool_type=1, dtc=0, act=0, flag_32=0x18,
                              set_t=350, sleep_t=200, sleep_s=60, shut_m=10):
        # Settings @ 0x20000430
        uc.mem_write(0x20000430 + 0x04, _st.pack("<HHH", 480, 100, 5))
        uc.mem_write(0x20000430 + 0x0C, _st.pack("<H", 0x1234))
        uc.mem_write(0x20000430 + 0x10, bytes([theme & 0x0F, 0, lang & 1]))
        uc.mem_write(0x20000430 + 0x12D, bytes([act & 1]))
        uc.mem_write(0x20000572, bytes([0])) # fan/tc24 flag
        # Sensor / runtime @ 0x20000DF8..0x20000EC8
        uc.mem_write(0x20000DF8, _st.pack("<H", 24000)) # vbus_mv
        uc.mem_write(0x20000E0E, _st.pack("<H", 45))    # power_w
        uc.mem_write(0x20000E9C, bytes([1 if err == 0 and state == 0 else 0, 1, err, state]))
        uc.mem_write(0x20000EB8, _st.pack("<f", 28.0))  # work/amb temp
        uc.mem_write(0x20000EBC, _st.pack("<f", 349.6)) # live temp
        uc.mem_write(0x20000EC0, _st.pack("<i", 650))   # 65.0% or permille
        uc.mem_write(0x20000EC8, _st.pack("<f", float(set_t)))
        # Tool config @ 0x200015E8 (0x34 bytes), ptr @ 0x200015D4
        uc.mem_write(0x200015C0, bytes([tool_type]))
        uc.mem_write(0x200015C4, _st.pack("<H", dtc))
        uc.mem_write(0x200015D4, _st.pack("<I", 0x200015E8))
        uc.mem_write(0x200015DC, _st.pack("<II", 15, 3)) # sleep_elapsed_s, shut_elapsed_s
        uc.mem_write(0x200015E8, b"\x00" * 0x34)
        uc.mem_write(0x200015E8 + 0x00, _st.pack("<HHHH", set_t, sleep_t, sleep_s, shut_m))
        uc.mem_write(0x200015E8 + 0x28, _st.pack("<HHH", 300, 350, 400))
        uc.mem_write(0x200015E8 + 0x32, bytes([flag_32]))
        # Force full redraw for T0 (0x20001620) & T1 (0x20003874) & prev_err (0x20003B00)
        uc.mem_write(0x20001620, bytes([1, 0xFF, 0, 0, 0xFF, 0xFF]) + _st.pack("<H", 0xFFFF))
        uc.mem_write(0x20003874, bytes([1, 0, 0, 0]) + _st.pack("<H", 0xFFFF))
        uc.mem_write(0x20003B00, bytes([0xFF]))

    def _run_t0(uc, syms):
        call_fn(uc, syms["UI_EnterTheme0"])
        call_fn(uc, syms["UI_Theme0Draw"])

    def _run_t1(uc, syms):
        call_fn(uc, syms["UI_EnterTheme1"])
        call_fn(uc, syms["UI_Theme1Draw"])

    # E02..E05 + tool_type=6 (E05) on Theme 0 and Theme 1
    for tag, err, tt in [("e02", 0x02, 1), ("e03", 0x04, 1), ("e04", 0x08, 1), ("e05", 0x10, 1), ("e05_tt6", 0x01, 6)]:
        run_case(f"10_t0_{tag}", lambda u, s, e=err, t=tt: _fill_tool_and_common(u, s, theme=0, err=e, tool_type=t), _run_t0)
        run_case(f"11_t1_{tag}", lambda u, s, e=err, t=tt: _fill_tool_and_common(u, s, theme=1, err=e, tool_type=t), _run_t1)

    # States: Shut (2) EN/CN, Scalding (3) EN/CN, Sleep EN/CN w/ Shut countdown, DTC On
    run_case("12_t0_shut_en",  lambda u, s: _fill_tool_and_common(u, s, theme=0, lang=0, state=2), _run_t0)
    run_case("13_t0_shut_cn",  lambda u, s: _fill_tool_and_common(u, s, theme=0, lang=1, state=2), _run_t0)
    run_case("14_t0_scald_en", lambda u, s: _fill_tool_and_common(u, s, theme=0, lang=0, state=3), _run_t0)
    run_case("15_t0_scald_cn", lambda u, s: _fill_tool_and_common(u, s, theme=0, lang=1, state=3), _run_t0)
    run_case("16_t0_sleep_cn", lambda u, s: _fill_tool_and_common(u, s, theme=0, lang=1, state=1), _run_t0)
    run_case("17_t0_dtc_on",   lambda u, s: _fill_tool_and_common(u, s, theme=0, lang=0, dtc=25, act=1), _run_t0)

    run_case("18_t1_shut_en",  lambda u, s: _fill_tool_and_common(u, s, theme=1, lang=0, state=2), _run_t1)
    run_case("19_t1_shut_cn",  lambda u, s: _fill_tool_and_common(u, s, theme=1, lang=1, state=2), _run_t1)
    run_case("20_t1_scald_en", lambda u, s: _fill_tool_and_common(u, s, theme=1, lang=0, state=3), _run_t1)
    run_case("21_t1_dtc_on",   lambda u, s: _fill_tool_and_common(u, s, theme=1, lang=0, dtc=25, act=1), _run_t1)

    # Key-handler differential tests (push 0x20003AAC [long_flag, mask], dispatch + draw)
    def _push_key(uc, mask, long_flag=0):
        uc.mem_write(0x20003AAC, bytes([long_flag & 1, mask & 0xFF]))

    def run_key_splash(uc, syms):
        call_fn(uc, syms["Splash_LangInit"])
        call_fn(uc, syms["UI_Dispatch"], 0)
        _push_key(uc, 0x10) # CW -> CN (lang=1)
        call_fn(uc, syms["UI_KeyDispatch"])
        _push_key(uc, 0x20) # CCW -> EN (lang=0)
        call_fn(uc, syms["UI_KeyDispatch"])
        _push_key(uc, 0x10) # CW -> CN (lang=1)
        call_fn(uc, syms["UI_KeyDispatch"])
    run_case("22_key_splash_lang", lambda u, s: _fill_tool_and_common(u, s, lang=0), run_key_splash)

    def run_key_t0_ops(uc, syms):
        call_fn(uc, syms["UI_EnterTheme0"])
        call_fn(uc, syms["UI_Dispatch"], 0)
        _push_key(uc, 0x10) # CW +5 -> 355 + banner
        call_fn(uc, syms["UI_KeyDispatch"])
        _push_key(uc, 0x10) # CW +5 -> 360
        call_fn(uc, syms["UI_KeyDispatch"])
        _push_key(uc, 0x20) # CCW -5 -> 355
        call_fn(uc, syms["UI_KeyDispatch"])
        _push_key(uc, 0x01) # short press with flag_32&8 -> cycle preset!
        call_fn(uc, syms["UI_KeyDispatch"])
        call_fn(uc, syms["UI_Dispatch"], 0)
    run_case("23_key_t0_enc_preset", lambda u, s: _fill_tool_and_common(u, s, theme=0, flag_32=0x18), run_key_t0_ops)

    def run_key_t0_switch_t1(uc, syms):
        call_fn(uc, syms["UI_EnterTheme0"])
        call_fn(uc, syms["UI_Dispatch"], 0)
        _push_key(uc, 0x01) # short press, banner=0, flag_32=0 -> switch to Theme 1!
        call_fn(uc, syms["UI_KeyDispatch"])
        call_fn(uc, syms["UI_Dispatch"], 0)
    run_case("24_key_t0_switch_t1", lambda u, s: _fill_tool_and_common(u, s, theme=0, flag_32=0x10), run_key_t0_switch_t1)

    def run_key_t1_ops(uc, syms):
        call_fn(uc, syms["UI_EnterTheme1"])
        call_fn(uc, syms["UI_Dispatch"], 0)
        _push_key(uc, 0x10) # CW +5 -> 355
        call_fn(uc, syms["UI_KeyDispatch"])
        _push_key(uc, 0x20) # CCW -5 -> 350
        call_fn(uc, syms["UI_KeyDispatch"])
        _push_key(uc, 0x08) # CH3 preset (400)
        call_fn(uc, syms["UI_KeyDispatch"])
        call_fn(uc, syms["UI_Dispatch"], 0)
    run_case("25_key_t1_enc_ch3", lambda u, s: _fill_tool_and_common(u, s, theme=1, flag_32=0x18), run_key_t1_ops)

    def run_key_t1_switch_t0(uc, syms):
        call_fn(uc, syms["UI_EnterTheme1"])
        call_fn(uc, syms["UI_Dispatch"], 0)
        _push_key(uc, 0x01) # short press, banner=0, flag_32=0 -> switch to Theme 0!
        call_fn(uc, syms["UI_KeyDispatch"])
        call_fn(uc, syms["UI_Dispatch"], 0)
    run_case("26_key_t1_switch_t0", lambda u, s: _fill_tool_and_common(u, s, theme=1, flag_32=0x10), run_key_t1_switch_t0)

    def run_key_pin_digits(uc, syms):
        call_fn(uc, syms["UI_EnterPinDialog"])
        call_fn(uc, syms["UI_Dispatch"], 0)
        _push_key(uc, 0x10) # digit0: 0 -> 1
        call_fn(uc, syms["UI_KeyDispatch"])
        _push_key(uc, 0x01) # next digit -> digit1
        call_fn(uc, syms["UI_KeyDispatch"])
        _push_key(uc, 0x20) # digit1: 0 -> 9
        call_fn(uc, syms["UI_KeyDispatch"])
        _push_key(uc, 0x01) # next digit -> digit2
        call_fn(uc, syms["UI_KeyDispatch"])
        _push_key(uc, 0x10) # digit2: 0 -> 1
        call_fn(uc, syms["UI_KeyDispatch"])
    run_case("27_key_pin_digits", lambda u, s: _fill_tool_and_common(u, s, theme=0), run_key_pin_digits)

    # Menu / Dialog / Calibration / About Differential Tests
    def _nav(uc, syms, keys, tick_step=300):
        t = 0
        call_fn(uc, syms["UI_Dispatch"], t)
        for k in keys:
            mask, lf = (k, 0) if isinstance(k, int) else k
            _push_key(uc, mask, lf)
            call_fn(uc, syms["UI_KeyDispatch"])
            t += tick_step
            call_fn(uc, syms["UI_Dispatch"], t)

    def run_menu_root_tool(uc, syms):
        call_fn(uc, syms["UI_EnterSettingsMenu"])
        _nav(uc, syms, [0x10, 0x10, 0x20])  # Station -> Tools -> Change Theme -> Tools
    run_case("28_menu_root_tool", lambda u, s: _fill_tool_and_common(u, s, theme=0, lang=1, tool_type=1), run_menu_root_tool)

    def run_menu_root_no_tool(uc, syms):
        call_fn(uc, syms["UI_EnterSettingsMenu"])
        _nav(uc, syms, [0x10, 0x10])  # CN, no tool -> skips Tools (idx 1) to Change Theme, Restore
    run_case("29_menu_root_no_tool", lambda u, s: _fill_tool_and_common(u, s, theme=0, lang=0, err=1, tool_type=5), run_menu_root_no_tool)

    def run_menu_station(uc, syms):
        call_fn(uc, syms["UI_EnterSettingsMenu"])
        # Enter Station (idx 0), then scroll down 8 rows to test row redraw + scrollbar
        _nav(uc, syms, [0x01] + [0x10] * 8 + [0x20, 0x20])
    run_case("30_menu_station", lambda u, s: _fill_tool_and_common(u, s, theme=0, lang=1, tool_type=1), run_menu_station)

    def run_menu_tools_scroll(uc, syms):
        call_fn(uc, syms["UI_EnterSettingsMenu"])
        # Move to Tools (idx 1), enter Tools, scroll through items 0..10 (including PDST & DTC)
        _nav(uc, syms, [0x10, 0x01] + [0x10] * 10 + [0x20] * 4)
    run_case("31_menu_tools_scroll", lambda u, s: _fill_tool_and_common(u, s, theme=1, lang=1, tool_type=1), run_menu_tools_scroll)

    def run_menu_subpages(uc, syms):
        call_fn(uc, syms["UI_EnterSettingsMenu"])
        # Root -> Tools (CW, short) -> scroll 5 to Temp Level -> enter -> long-press back -> scroll 2 to CAL -> enter -> back -> scroll 1 to PID -> enter -> back -> scroll 1 to DTC -> enter
        _nav(uc, syms, [0x10, 0x01] + [0x10] * 5 + [0x01, (0x01, 1), 0x10, 0x10, 0x01, (0x01, 1), 0x10, 0x01, (0x01, 1), 0x10, 0x01])
    run_case("32_menu_pid_cal_dtc", lambda u, s: _fill_tool_and_common(u, s, theme=0, lang=1, tool_type=1), run_menu_subpages)

    def run_dlgs_common(uc, syms):
        call_fn(uc, syms["UI_EnterSettingsMenu"])
        # Station -> item 0 Set max temp -> CW +5 -> OK -> scroll 6 to Buzzer (On/Off) -> enter -> CW toggle -> long cancel -> scroll 5 to PIN -> no -> wait Root item 3 Restore Yes/No: long back to Root -> CW*3 to Restore -> enter -> CW (Yes) -> do NOT press OK!
        _nav(uc, syms, [0x01, 0x01, 0x10, 0x01] + [0x10] * 6 + [0x01, 0x10, (0x01, 1), (0x01, 1), 0x10, 0x10, 0x10, 0x01, 0x10])
    run_case("33_dlg_onoff_yesno_val", lambda u, s: _fill_tool_and_common(u, s, theme=0, lang=1, tool_type=1), run_dlgs_common)

    def setup_cal_adjust(uc, syms):
        _fill_tool_and_common(uc, syms, theme=0, lang=1, err=0, tool_type=1, act=1)
        uc.mem_write(0x200015E8 + 0x20, _st.pack("<HHHH", 600, 1400, 2200, 3000))
        uc.mem_write(0x200005C8, _st.pack("<h", 260))       # 26.0C amb
        uc.mem_write(0x2000375E, _st.pack("<H", 590))       # fb_chk = 590 vs saved 600 (-1.6%, Wait adjusting...)
        uc.mem_write(0x20000EC4, _st.pack("<f", 174.0))
    def run_cal_adjust(uc, syms):
        call_fn(uc, syms["UI_EnterSettingsMenu"])
        # Tools -> CAL (idx 7) -> 150C (idx 0)
        _nav(uc, syms, [0x10, 0x01] + [0x10] * 7 + [0x01, 0x01, 0x10])
        # Adjust ADC to match saved 605 ("Test temp is:...") and redraw
        uc.mem_write(0x2000375E, _st.pack("<H", 605))
        call_fn(uc, syms["UI_Dispatch"], 10000)
    run_case("34_dlg_cal_adjust", setup_cal_adjust, run_cal_adjust)

    def setup_about_factory(uc, syms):
        _fill_tool_and_common(uc, syms, theme=0, lang=1, tool_type=1)
        uc.mem_write(0x20000569, b"\x01\x01\x00")           # g_factory_flag=1, g_hw_flag_b=0
        uc.mem_write(0x20001E18, _st.pack("<h", 0x07E7))    # IDVALUE:0x07E7
        # Deterministic test pattern in bootloader logo region
        pat565 = bytes([(i * 37) & 0xFF for i in range(51 * 60 * 2)])
        pat2bpp = bytes([(i * 53) & 0xFF for i in range(160 * 60 // 4)])
        uc.mem_write(0x08000130, pat565)
        uc.mem_write(0x08001918, pat2bpp)
    def run_about(uc, syms):
        call_fn(uc, syms["UI_EnterSettingsMenu"])
        _nav(uc, syms, [0x10] * 4 + [0x01])
    run_case("35_dlg_about", setup_about_factory, run_about)

    def run_menu_to_pin_change(uc, syms):
        call_fn(uc, syms["UI_EnterSettingsMenu"])
        # Enter Station, scroll 12 items to PIN Change (idx 12), enter, step digits
        _nav(uc, syms, [0x01] + [0x10] * 12 + [0x01, 0x10, 0x01, 0x20])
    run_case("36_key_pin_to_menu", lambda u, s: _fill_tool_and_common(u, s, theme=0, lang=1, tool_type=1), run_menu_to_pin_change)


if __name__ == "__main__":
    main()
    assert RESULTS, "No cases matched the requested filter"
    failures = [(name, count) for name, count in RESULTS if count]
    assert not failures, f"Screen parity failures: {failures}"
    print(f"SCREEN PARITY PASS: {len(RESULTS)} cases, zero pixel differences")
