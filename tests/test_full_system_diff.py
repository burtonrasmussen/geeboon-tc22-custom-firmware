#!/usr/bin/env python3
"""
Full-system offline differential test harness comparing stock TC22 v1.28 ROM
against build/tc22_fw_dryrun.bin from Reset_Handler in Unicorn.

Simulates Cortex-M3/M4 Reset, SVC, SysTick, PendSV, NVIC IRQs (TIM6, ADC3,
TIM1_UP/CC), RCC, FLASH, BKP, GPIO, TIM, ADC, DMA1/DMA2, USART1, and SPI/LCD
with hardware-gated DMA/sensor physics.

Zero patches/pre-seeded SRAM shortcuts: firmware must configure clocks,
settings/BKP, PB0 sensor power, DMA/ADC, RTOS tasks, UI mode/menus, and
UART/Fan peripherals all on its own from Reset_Handler.
"""

from emulator_guard import require_correct_thumb_execution

import os
import struct
import sys
import unittest
from functools import lru_cache

from unicorn import (
    Uc,
    UC_ARCH_ARM,
    UC_MODE_THUMB,
    UC_MODE_MCLASS,
    UC_HOOK_CODE,
    UC_HOOK_INTR,
    UC_HOOK_MEM_READ,
    UC_HOOK_MEM_WRITE,
    UC_PROT_ALL,
)
from unicorn.arm_const import (
    UC_CPU_ARM_CORTEX_M3,
    UC_ARM_REG_R0,
    UC_ARM_REG_R1,
    UC_ARM_REG_R2,
    UC_ARM_REG_R3,
    UC_ARM_REG_R12,
    UC_ARM_REG_LR,
    UC_ARM_REG_PC,
    UC_ARM_REG_SP,
    UC_ARM_REG_MSP,
    UC_ARM_REG_PSP,
    UC_ARM_REG_CONTROL,
    UC_ARM_REG_PRIMASK,
    UC_ARM_REG_BASEPRI,
    UC_ARM_REG_IPSR,
    UC_ARM_REG_XPSR,
    UC_ARM_REG_XPSR_NZCVQ,
)

REPO_DIR = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
STOCK_BIN = os.path.join(REPO_DIR, "firmware", "stock", "TC24_TC22_1.28_20260509.bin")
C_FW_BIN = os.path.join(REPO_DIR, "build", "tc22_fw_dryrun.bin")
C_FW_NM = os.path.join(REPO_DIR, "build", "tc22_fw_dryrun.nm")
NORMAL_FW_BIN = os.path.join(REPO_DIR, "build", "tc22_fw.bin")

APP_BASE = 0x0800C000
CFG_FLASH_ADDR = 0x0800B800


@lru_cache(maxsize=1)
def classic_migrated_cfg():
    """v1.28-style saved settings block that v1.31 will not migrate.

    Tests that assert stock-vs-C parity on Classic-theme screens, backlight
    draws or closed-loop heating boot both images from this block so the
    intentional v1.31 Graph/scalding defaults do not change the scenario.
    The +0x13 marker is present, so Board_InitFromBkp leaves it untouched.
    """
    virgin = TC22BoardSim(STOCK_BIN, cfg_page=None)
    virgin.boot(300)
    cfg = bytearray(virgin.uc.mem_read(ADDR_SETTINGS, 0x130))
    cfg[0x10] = 0x30   # Classic theme, scalding protection disabled
    cfg[0x13] = 0x31   # v1.31 migration marker: no first-boot delta
    cfg[0x12D] = 0x02  # keep the first-boot language selector pending
    return bytes(cfg)

# Shared hardware-fixed SRAM addresses used across both stock & C firmware
ADDR_SETTINGS = 0x20000430       # tc22_settings_t (~0x144 bytes)
ADDR_ADC3_BUF = 0x200005D0       # ADC3 DMA buffer (500 x 32-bit or 1000 halfwords)
ADDR_ADC1_BUF = 0x2000363C       # ADC1/2 dual-mode DMA buffer (30 x 32-bit pairs)
ADDR_CURR_MA = 0x20000E06
ADDR_CTRL_STATE = 0x20000E4C
ADDR_ERROR_FLAGS = 0x20000E9E
ADDR_TOOL_STATE = 0x20000E9F
ADDR_TOOL_MODEL = 0x200015C0
ADDR_PRESET_PTR = 0x200015D4
ADDR_DEFAULT_PRESET = 0x200015E8
ADDR_DETECT_CTX = 0x20001A30
ADDR_UI_MODE = 0x20003ACB
ADDR_UI_TICK_CNT = 0x20003ACC
ADDR_SCREEN_DRAW = 0x20003AE0
ADDR_SCREEN_KEY = 0x20003AE4
ADDR_MENU_KEY = 0x20003AE8
ADDR_MENU_DRAW = 0x20003AEC


def load_nm_symbols(path):
    syms = {}
    if not os.path.exists(path):
        return syms
    with open(path, "r") as f:
        for line in f:
            parts = line.strip().split()
            if len(parts) >= 3:
                try:
                    syms[parts[2]] = int(parts[0], 16)
                except ValueError:
                    pass
    return syms


class TC22BoardSim:
    """Cycle-approximate STM32/GD32F103 + TC22 board hardware simulator."""

    def __init__(self, bin_path, cfg_page=None, hard_ver=0x012C, boot_ver=0x0101):
        with open(bin_path, "rb") as f:
            self.rom = f.read()
        self.bin_path = os.path.abspath(bin_path)
        self.hard_ver = hard_ver
        self.boot_ver = boot_ver

        require_correct_thumb_execution()
        self.uc = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
        self.uc.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_M3)

        # Flash 512KB (0x08000000 .. 0x08080000), System/Option bytes (0x1FFFF000..0x20000000), SRAM 64KB
        self.uc.mem_map(0x08000000, 0x00080000, UC_PROT_ALL)
        self.uc.mem_map(0x1FFFF000, 0x00001000, UC_PROT_ALL)
        self.uc.mem_map(0x20000000, 0x00010000, UC_PROT_ALL)
        # Peripherals + Bit-Band alias (0x42000000..0x42800000 covers 0x40000000..0x40040000) + SCS
        self.uc.mem_map(0x40000000, 0x00100000, UC_PROT_ALL)
        self.uc.mem_map(0x42000000, 0x00800000, UC_PROT_ALL)
        # GD32 USBFS (0x50000000): read-as-zero window for the polled USB
        # debug stack. Full-system tests do not enumerate; they only need the
        # init/poll path to complete without faulting or waiting on a set bit.
        self.uc.mem_map(0x50000000, 0x00010000, UC_PROT_ALL)
        self.uc.mem_write(0x50000000, b"\x00" * 0x10000)
        self.uc.mem_map(0xE0000000, 0x00100000, UC_PROT_ALL)

        # Fill blank flash & option bytes
        self.uc.mem_write(0x08000000, b"\xFF" * 0x00080000)
        self.uc.mem_write(0x1FFFF000, b"\xFF" * 0x00001000)
        self.uc.mem_write(0x1FFFF7E0, struct.pack("<H", 512))          # Flash size 512KB
        self.uc.mem_write(0x1FFFF808, struct.pack("<H", 0x0FFF))       # Read/write option bytes configured
        # Load stock StyleColorAddr + picbin (0x08040900..0x080661FF) as baseline flash asset partition;
        # self.rom overwrites anything overlapping from APP_BASE upwards.
        if os.path.exists(STOCK_BIN):
            with open(STOCK_BIN, "rb") as sf:
                stock_rom = sf.read()
            bg_off = 0x08040900 - APP_BASE
            if len(stock_rom) > bg_off:
                self.uc.mem_write(0x08040900, stock_rom[bg_off:])
        self.uc.mem_write(APP_BASE, self.rom)
        if cfg_page is not None:
            self.uc.mem_write(CFG_FLASH_ADDR, cfg_page)

        # Backing stores for key peripherals
        self.mmio = {}
        self._init_peripherals()

        # Physical/environmental state
        self.tip_inserted = False
        self.tip_tc_adc = 2048      # ~28C cold thermocouple baseline (~mid-scale or zero-offset)
        self.tip_curr_adc = 2600    # current ADC when heater energized
        self.amb_ntc_adc = 1980     # ~28C NTC ADC (10k @ 25C ~2048)
        self.vbus_adc = 2980        # ~24.0V bus
        self.pa15_pressed = False   # Encoder push button (active LOW)
        self.pc10_enc_b = 1         # Encoder B
        self.pc11_enc_a = 1         # Encoder A
        self.pb5_shake = 1
        self.pb6_tilt = 0
        self.pb7_stand = 1          # 1 = picked up (in-hand / active)

        # Telemetry & assertions
        self.flash_writes = []
        self.flash_unlocks = 0
        self.pb1_ever_high = False
        self.tim1_ccr4_nonzero = False
        self.lcd_writes = 0
        self.lcd_fb = bytearray(320 * 240 * 2)  # Big-endian RGB565 GRAM mirror (matches picbin / LCD bus)
        self._lcd_cmd = 0
        self._lcd_pidx = 0
        self._lcd_x0 = 0
        self._lcd_x1 = 319
        self._lcd_y0 = 0
        self._lcd_y1 = 239
        self._lcd_x = 0
        self._lcd_y = 0
        self._lcd_hi = None
        self._gpio_odr = {
            0x40010800: 0,
            0x40010C00: 0x0200,
            0x40011000: 0,
            0x40011400: 0,
        }
        self.buzzer_events = 0
        self.pendsv_count = 0
        self.systick_count = 0
        self.tim6_count = 0
        self.tim1_cc_count = 0
        self.adc3_irq_count = 0
        self.nvic_iser = [0] * 8
        self.sr_shadow = {}
        self._pendsv_pending = False
        self.exception_stack = []
        self._resume_pc = None
        self.stop_reason = None
        self.total_steps = 0
        self.ms_elapsed = 0
        self._systick_armed_ms = 0

        # Pre-check vector table
        self.init_msp, self.reset_pc = struct.unpack_from("<II", self.rom, 0)
        self.uc.reg_write(UC_ARM_REG_MSP, self.init_msp)
        self.uc.reg_write(UC_ARM_REG_SP, self.init_msp)
        self.uc.reg_write(UC_ARM_REG_PSP, 0)
        self.uc.reg_write(UC_ARM_REG_CONTROL, 0)
        self.uc.reg_write(UC_ARM_REG_PRIMASK, 0)
        self.uc.reg_write(UC_ARM_REG_BASEPRI, 0)
        self.uc.reg_write(UC_ARM_REG_IPSR, 0)

        self._install_hooks()
        # Observe completed UI calls without skipping or changing firmware code.
        # Equal virtual delays do not guarantee equal render completion for the
        # stock compiler and reconstructed C compiler.
        self.ui_frames = {}
        self.ui_framebuffers = {}
        self._ui_inflight = None
        self._ui_return_hooks = {}
        dispatch = (0x080366D8 if self.bin_path == STOCK_BIN
                    else load_nm_symbols(os.path.splitext(self.bin_path)[0] + ".nm")["UI_Dispatch"])
        self.uc.hook_add(UC_HOOK_CODE, self._on_ui_dispatch, begin=dispatch, end=dispatch)

    def _ui_frame_key(self):
        mode = self.r8(ADDR_UI_MODE)
        callback = self.r32(ADDR_MENU_DRAW if mode == 1 else ADDR_SCREEN_DRAW)
        return mode, callback

    def _on_ui_dispatch(self, uc, address, size, user_data):
        ret = uc.reg_read(UC_ARM_REG_LR) & ~1
        self._ui_inflight = (ret, uc.reg_read(UC_ARM_REG_SP), self._ui_frame_key())
        if ret not in self._ui_return_hooks:
            self._ui_return_hooks[ret] = uc.hook_add(
                UC_HOOK_CODE, self._on_ui_return, begin=ret, end=ret)

    def _on_ui_return(self, uc, address, size, user_data):
        if self._ui_inflight is None:
            return
        ret, sp, key = self._ui_inflight
        if address == ret and uc.reg_read(UC_ARM_REG_SP) == sp and not self.exception_stack:
            self.ui_frames[key] = self.ui_frames.get(key, 0) + 1
            self.ui_framebuffers[key] = bytes(self.lcd_fb)
            self._ui_inflight = None

    def wait_for_ui_frame(self, timeout_ms=10000):
        """Return the next completed frame for the current screen, or fail."""
        key = self._ui_frame_key()
        before = self.ui_frames.get(key, 0)
        for _ in range(0, timeout_ms, 20):
            self.step_ms(20)
            if self.stop_reason:
                raise AssertionError(f"Firmware stopped while rendering: {self.stop_reason}")
            if self._ui_frame_key() != key:
                raise AssertionError("Screen changed while waiting for its frame")
            if self.ui_frames.get(key, 0) > before:
                return self.ui_framebuffers[key]
        raise AssertionError(f"No completed frame for {key!r} within {timeout_ms} virtual ms")

    def _init_peripherals(self):
        # BKP registers: 0x40006C08=BootVER, 0x0C=HardVER, 0x10..0x20 board opts
        self.w32(0x40006C08, self.boot_ver)
        self.w32(0x40006C0C, self.hard_ver)
        self.w32(0x40006C10, 0x0001)
        self.w32(0x40006C14, 150)     # vbus scale / option
        self.w32(0x40006C18, 0)
        self.w32(0x40006C1C, 0)
        self.w32(0x40006C20, 0)
        # SysTick defaults
        self.w32(0xE000E010, 0)       # CTRL
        self.w32(0xE000E014, 0)       # LOAD
        self.w32(0xE000E018, 0)       # VAL
        self.w32(0xE000ED04, 0)       # ICSR
        # GPIO default reset values
        for base in (0x40010800, 0x40010C00, 0x40011000, 0x40011400):
            self.w32(base + 0x00, 0x44444444)
            self.w32(base + 0x04, 0x44444444)
            self.w32(base + 0x08, 0x0000FFFF)
            self.w32(base + 0x0C, 0x0200 if base == 0x40010C00 else 0)  # Bootloader leaves PB9 ODR=1 (backlight/handoff)

    def r8(self, addr):
        return self.uc.mem_read(addr, 1)[0]

    def r16(self, addr):
        return struct.unpack("<H", self.uc.mem_read(addr, 2))[0]

    def r32(self, addr):
        return struct.unpack("<I", self.uc.mem_read(addr, 4))[0]

    def w32(self, addr, val):
        self.uc.mem_write(addr, struct.pack("<I", val & 0xFFFFFFFF))

    def get_gpio_idr(self, base):
        crl = self.r32(base + 0x00)
        crh = self.r32(base + 0x04)
        odr = self.r32(base + 0x0C)
        # Build input pin state
        ext = 0xFFFF
        if base == 0x40010800:  # GPIOA
            if self.pa15_pressed:
                ext &= ~(1 << 15)
        elif base == 0x40010C00:  # GPIOB
            if not self.pb5_shake:
                ext &= ~(1 << 5)
            if not self.pb6_tilt:
                ext &= ~(1 << 6)
            if not self.pb7_stand:
                ext &= ~(1 << 7)
            # PB9 kept high (board power / boot run sense checked in PreLoop)
            ext |= (1 << 9)
        elif base == 0x40011000:  # GPIOC
            if not self.pc10_enc_b:
                ext &= ~(1 << 10)
            if not self.pc11_enc_a:
                ext &= ~(1 << 11)
        idr = 0
        for pin in range(16):
            cfg = (crl >> (pin * 4)) & 0xF if pin < 8 else (crh >> ((pin - 8) * 4)) & 0xF
            if (cfg & 0x3) != 0:
                bit = (odr >> pin) & 1
            elif (base == 0x40010800 and pin == 15) or (base == 0x40010C00 and pin in (5, 6, 7, 9)) or (base == 0x40011000 and pin in (10, 11)):
                bit = (ext >> pin) & 1
            elif (cfg & 0xC) == 0x8:
                bit = (odr >> pin) & 1  # Honor IPU (ODR=1) vs IPD (ODR=0, e.g. PC13!)
            else:
                bit = (ext >> pin) & 1
            idr |= (bit << pin)
        return idr

    def is_pb0_powered(self):
        crl = self.r32(0x40010C00 + 0x00)
        odr = self.r32(0x40010C00 + 0x0C)
        pb0_mode = crl & 0x3
        return pb0_mode != 0 and ((odr & 1) != 0)

    def _install_hooks(self):
        self.uc.hook_add(UC_HOOK_MEM_READ, self._on_mem_read, begin=0x40000000, end=0xE0100000)
        self.uc.hook_add(UC_HOOK_MEM_WRITE, self._on_mem_write, begin=0x08000000, end=0xE0100000)
        self.uc.hook_add(UC_HOOK_INTR, self._on_intr)

    def _refresh_mmio(self, addr):
        base = addr & ~0x3FF
        off = addr & 0x3FF
        if addr == 0x40021000:  # RCC_CR
            cr = self.r32(addr)
            if cr & 0x01:
                cr |= 0x02      # HSIRDY
            if cr & (1 << 16):
                cr |= (1 << 17) # HSERDY
            if cr & (1 << 24):
                cr |= (1 << 25) # PLLRDY
            self.w32(addr, cr)
        elif addr == 0x40021004:  # RCC_CFGR
            cfgr = self.r32(addr)
            sw = cfgr & 0x3
            cfgr = (cfgr & ~0xC) | (sw << 2)
            self.w32(addr, cfgr)
        elif addr == 0x4002200C:  # FLASH_SR
            self.w32(addr, 0)
        elif base in (0x40010800, 0x40010C00, 0x40011000, 0x40011400) and off in (0x08, 0x0A):
            self.w32(base + 0x08, self.get_gpio_idr(base))
        elif base in (0x40013000, 0x40003800) and off in (0x08, 0x0A):  # SPI1/SPI2 SR
            self.w32(base + 0x08, 0x0003)  # TXE | RXNE, !BSY
        elif base == 0x40013800 and off in (0x00, 0x02):  # USART1 SR
            self.w32(base + 0x00, 0x00C0)  # TXE | TC
        elif base in (0x40012400, 0x40012800, 0x40013C00) and off == 0x08:  # ADC CR2
            # Auto-clear RSTCAL (bit3) and CAL (bit2) so calibration wait exits immediately
            cr2 = self.r32(addr)
            self.w32(addr, cr2 & ~0x0C)
        elif base in (0x40012400, 0x40012800, 0x40013C00) and off == 0x00:  # ADC SR (rc_w0)
            sr = self.sr_shadow.get(addr, 0)
            if (self.r32(base + 0x04) & 0xA0) == 0:
                sr |= 0x02
            self.w32(addr, sr)
        elif addr in (0x40012C10, 0x40000010, 0x40000410, 0x40000810, 0x40000C10, 0x40001010, 0x40001410, 0x40013410):  # TIMx SR (rc_w0)
            self.w32(addr, self.sr_shadow.get(addr, 0))
        elif 0xE000E100 <= addr < 0xE000E120:  # NVIC ISER
            self.w32(addr, self.nvic_iser[(addr - 0xE000E100) >> 2])
        elif addr == 0xE000ED04:  # SCB->ICSR read
            cur = self.r32(addr) & ~(1 << 28)
            if self._pendsv_pending:
                cur |= (1 << 28)
            self.w32(addr, cur)

    def _on_mem_read(self, uc, access, addr, size, value, user_data):
        if 0x40005C00 <= addr < 0x40006200:
            # USBD + PMA read-as-zero window: the full-system tests do not
            # enumerate USB; this prevents the USBD library from seeing
            # random RAM bits as pending interrupts.
            self.uc.mem_write(addr & ~0x3, b"\x00\x00\x00\x00")
            return
        if 0x50000000 <= addr < 0x50100000:
            # rc_w0/self-clearing USBFS model: present zero before the CPU read
            # so reset/flush wait loops terminate.
            self.uc.mem_write(addr & ~0x3, b"\x00\x00\x00\x00")
            return
        if 0x42000000 <= addr < 0x42800000:
            delta = addr - 0x42000000
            word_addr = 0x40000000 + ((delta >> 5) & ~3)
            bit = (delta >> 2) & 31
            self._refresh_mmio(word_addr)
            val = (self.r32(word_addr) >> bit) & 1
            self.w32(addr, val)
            return
        self._refresh_mmio(addr & ~0x3 if (addr & 0x3) else addr)

    def _handle_mmio_write(self, addr, size, value):
        base = addr & ~0x3FF
        off = addr & 0x3FF
        if base == 0x40022000:  # FLASH controller
            if off == 0x04 and value in (0x45670123, 0xCDEF89AB):
                self.flash_unlocks += 1
            elif off == 0x10 and (value & (0x02 | 0x04 | 0x40)):  # PER | MER | STRT
                self.flash_writes.append((addr, size, value))
        elif base in (0x40010800, 0x40010C00, 0x40011000, 0x40011400):
            odr = self._gpio_odr[base]
            old_odr = odr
            if off == 0x10:  # BSRR
                odr = (odr | (value & 0xFFFF)) & ~((value >> 16) & 0xFFFF)
                self._gpio_odr[base] = odr
                self.w32(base + 0x0C, odr)
            elif off == 0x14:  # BRR
                odr &= ~(value & 0xFFFF)
                self._gpio_odr[base] = odr
                self.w32(base + 0x0C, odr)
            elif off == 0x0C:  # ODR direct write
                odr = value & 0xFFFF
                self._gpio_odr[base] = odr
            if base == 0x40010C00:
                if odr & 0x02:
                    self.pb1_ever_high = True
                # 8080 parallel LCD latch on PB4 (WR) rising edge; RS=PB3, D0..7=PC0..7
                if not (old_odr & 0x10) and (odr & 0x10):
                    b = self._gpio_odr[0x40011000] & 0xFF
                    if odr & 0x08:  # RS=1 (Data)
                        c = self._lcd_cmd
                        if c == 0x2C:
                            hi = self._lcd_hi
                            if hi is None:
                                self._lcd_hi = b
                            else:
                                self._lcd_hi = None
                                x = self._lcd_x
                                y = self._lcd_y
                                if x < 320 and y < 240:
                                    idx = (y * 320 + x) * 2
                                    self.lcd_fb[idx] = hi
                                    self.lcd_fb[idx + 1] = b
                                x += 1
                                if x > self._lcd_x1:
                                    x = self._lcd_x0
                                    y += 1
                                    if y > self._lcd_y1:
                                        y = self._lcd_y0
                                self._lcd_x = x
                                self._lcd_y = y
                        elif c == 0x2A:
                            p = self._lcd_pidx
                            self._lcd_pidx = p + 1
                            if p == 0:
                                self._lcd_x0 = (self._lcd_x0 & 0xFF) | (b << 8)
                            elif p == 1:
                                self._lcd_x0 = (self._lcd_x0 & 0xFF00) | b
                            elif p == 2:
                                self._lcd_x1 = (self._lcd_x1 & 0xFF) | (b << 8)
                            elif p == 3:
                                self._lcd_x1 = (self._lcd_x1 & 0xFF00) | b
                        elif c == 0x2B:
                            p = self._lcd_pidx
                            self._lcd_pidx = p + 1
                            if p == 0:
                                self._lcd_y0 = (self._lcd_y0 & 0xFF) | (b << 8)
                            elif p == 1:
                                self._lcd_y0 = (self._lcd_y0 & 0xFF00) | b
                            elif p == 2:
                                self._lcd_y1 = (self._lcd_y1 & 0xFF) | (b << 8)
                            elif p == 3:
                                self._lcd_y1 = (self._lcd_y1 & 0xFF00) | b
                    else:  # RS=0 (Command)
                        self._lcd_cmd = b
                        self._lcd_pidx = 0
                        if b == 0x2C:
                            self._lcd_x = self._lcd_x0
                            self._lcd_y = self._lcd_y0
                            self._lcd_hi = None
            if base in (0x40010800, 0x40011000, 0x40011400) and off in (0x0C, 0x10, 0x14):
                self.lcd_writes += 1
        elif addr == 0x40012C40:  # TIM1->CCR4
            if (value & 0xFFFF) != 0:
                self.tim1_ccr4_nonzero = True
        elif base in (0x40013000, 0x40003800) and off == 0x0C:  # SPI_DR (LCD)
            self.lcd_writes += 1
        elif addr == 0x40020058 and (value & 1):  # DMA1_CH5->CCR enable (SPI2 LCD TX)
            self.lcd_writes += 1
        elif addr == 0x40013440 and (value & 0xFFFF) != 0:  # TIM8->CCR4 (buzzer)
            self.buzzer_events += 1
        elif addr == 0x4000083C and (value & 0xFFFF) != 0:  # TIM4->CCR3 (buzzer) or CCR4 (backlight)
            self.buzzer_events += 1
        elif addr == 0x40000438 and (value & 0xFFFF) != 0:  # TIM3 buzzer
            self.buzzer_events += 1
        elif addr in (0x40012400, 0x40012800, 0x40013C00, 0x40012C10, 0x40000010, 0x40000410, 0x40000810, 0x40000C10, 0x40001010, 0x40001410, 0x40013410):
            # STM32 ADC/TIM SR registers are rc_w0 (writing 0 clears bits, writing 1 has no effect)
            self.sr_shadow[addr] = self.sr_shadow.get(addr, 0) & value
        elif addr == 0xE000E018 or (addr == 0xE000E010 and (value & 1)
                                   and not (self.r32(addr) & 1)):
            # VAL clear / timer enable starts a countdown, not an immediate
            # exception at the end of this partially elapsed virtual ms.
            # This model remains quantized to 1 ms, not CPU-cycle accurate.
            self._systick_armed_ms = self.ms_elapsed
        elif addr == 0xE000ED04:  # SCB->ICSR
            if value & (1 << 28):
                self._pendsv_pending = True
            elif value & (1 << 27):
                self._pendsv_pending = False
        elif 0xE000E100 <= addr < 0xE000E120:  # NVIC ISER write-1-to-set
            self.nvic_iser[(addr - 0xE000E100) >> 2] |= value
        elif 0xE000E180 <= addr < 0xE000E1A0:  # NVIC ICER write-1-to-clear
            self.nvic_iser[(addr - 0xE000E180) >> 2] &= ~value

    def _on_mem_write(self, uc, access, addr, size, value, user_data):
        if 0x08000000 <= addr < 0x08080000:
            self.flash_writes.append((addr, size, value))
            return
        if 0x42000000 <= addr < 0x42800000:
            delta = addr - 0x42000000
            word_addr = 0x40000000 + ((delta >> 5) & ~3)
            bit = (delta >> 2) & 31
            cur = self.r32(word_addr)
            if value & 1:
                cur |= (1 << bit)
            else:
                cur &= ~(1 << bit)
            self.w32(word_addr, cur)
            self._handle_mmio_write(word_addr, 4, cur)
            return
        # Update ODR view immediately on direct ODR writes before safety check
        if (addr & ~0x3FF) in (0x40010800, 0x40010C00, 0x40011000, 0x40011400) and (addr & 0x3FF) == 0x0C:
            self.w32(addr, value & 0xFFFF)
        self._handle_mmio_write(addr, size, value)

    def _read_vector(self, idx):
        vtor = self.r32(0xE000ED08)
        if vtor == 0:
            vtor = APP_BASE
        return self.r32(vtor + idx * 4)

    def _push_exception_frame(self, exc_num, ret_pc=None):
        u = self.uc
        ctrl = u.reg_read(UC_ARM_REG_CONTROL)
        in_handler = len(self.exception_stack) > 0
        use_psp = (not in_handler) and ((ctrl & 2) != 0)
        sp_reg = UC_ARM_REG_PSP if use_psp else UC_ARM_REG_MSP
        sp_val = u.reg_read(sp_reg)
        if ret_pc is None:
            src_pc = self._resume_pc if self._resume_pc is not None else u.reg_read(UC_ARM_REG_PC)
            ret_pc = src_pc & ~1
        xpsr = u.reg_read(UC_ARM_REG_XPSR) | (1 << 24)
        frame = struct.pack(
            "<8I",
            u.reg_read(UC_ARM_REG_R0),
            u.reg_read(UC_ARM_REG_R1),
            u.reg_read(UC_ARM_REG_R2),
            u.reg_read(UC_ARM_REG_R3),
            u.reg_read(UC_ARM_REG_R12),
            u.reg_read(UC_ARM_REG_LR),
            ret_pc,
            xpsr,
        )
        sp_val -= 0x20
        u.mem_write(sp_val, frame)
        u.reg_write(sp_reg, sp_val)

        exc_return = 0xFFFFFFFD if use_psp else 0xFFFFFFF9
        self.exception_stack.append(exc_num)
        u.reg_write(UC_ARM_REG_CONTROL, ctrl & ~2)
        u.reg_write(UC_ARM_REG_XPSR, (xpsr & ~0x0600FC00 & ~0x1FF) | (exc_num & 0x1FF) | (1 << 24))
        u.reg_write(UC_ARM_REG_SP, u.reg_read(UC_ARM_REG_MSP))
        u.reg_write(UC_ARM_REG_LR, exc_return)
        handler = self._read_vector(exc_num)
        self._resume_pc = handler | 1
        u.emu_stop()

    def _pop_exception_frame(self, exc_return):
        u = self.uc
        if self.exception_stack:
            self.exception_stack.pop()

        # Check tail-chaining to PendSV when returning to thread mode
        icsr = self.r32(0xE000ED04)
        primask = u.reg_read(UC_ARM_REG_PRIMASK)
        basepri = u.reg_read(UC_ARM_REG_BASEPRI)
        if not self.exception_stack and (self._pendsv_pending or (icsr & (1 << 28))) and primask == 0 and basepri == 0:
            # Tail-chain PendSV without unstacking/restacking, keeping caller LR!
            self._pendsv_pending = False
            self.w32(0xE000ED04, icsr & ~(1 << 28))
            self.pendsv_count += 1
            self.exception_stack.append(14)
            u.reg_write(UC_ARM_REG_IPSR, 14)
            u.reg_write(UC_ARM_REG_LR, exc_return)
            self._resume_pc = self._read_vector(14) | 1
            u.emu_stop()
            return

        use_psp = (exc_return & 0x4) != 0
        sp_reg = UC_ARM_REG_PSP if use_psp else UC_ARM_REG_MSP
        sp_val = u.reg_read(sp_reg)
        r0, r1, r2, r3, r12, lr, ret_pc, xpsr = struct.unpack("<8I", u.mem_read(sp_val, 0x20))
        sp_val += 0x20
        u.reg_write(sp_reg, sp_val)
        u.reg_write(UC_ARM_REG_R0, r0)
        u.reg_write(UC_ARM_REG_R1, r1)
        u.reg_write(UC_ARM_REG_R2, r2)
        u.reg_write(UC_ARM_REG_R3, r3)
        u.reg_write(UC_ARM_REG_R12, r12)
        u.reg_write(UC_ARM_REG_LR, lr)
        next_ipsr = 0 if len(self.exception_stack) == 0 else (self.exception_stack[-1] & 0x1FF)
        u.reg_write(UC_ARM_REG_XPSR, (xpsr & ~0x1FF) | next_ipsr | (1 << 24))
        if len(self.exception_stack) == 0:
            ctrl = 2 if use_psp else 0
            u.reg_write(UC_ARM_REG_CONTROL, ctrl)
            u.reg_write(UC_ARM_REG_SP, sp_val)
        else:
            u.reg_write(UC_ARM_REG_CONTROL, 0)
            u.reg_write(UC_ARM_REG_SP, u.reg_read(UC_ARM_REG_MSP))

        u.reg_write(UC_ARM_REG_PC, ret_pc | 1)
        self._resume_pc = ret_pc | 1
        u.emu_stop()

    def _on_intr(self, uc, intno, user_data):
        pc = uc.reg_read(UC_ARM_REG_PC)
        if intno == 2:  # SVC #0
            self._push_exception_frame(11, ret_pc=pc)
        elif intno == 8:  # EXC_RETURN (0xFFFFFFF9 / 0xFFFFFFFD)
            lr_val = uc.reg_read(UC_ARM_REG_LR)
            exc_ret = lr_val if (lr_val & 0xFFFFFFF0) == 0xFFFFFFF0 else (pc | 1)
            self._pop_exception_frame(exc_ret)
        else:
            self.stop_reason = f"unhandled_intr:{intno}@{pc:#x}"
            uc.emu_stop()

    def _deliver_dma_adc_samples(self, fire_irq=True):
        """Deliver DMA1_CH1 (ADC1/2) & DMA2_CH5 (ADC3) frames ONLY if RCC/DMA/ADC are enabled."""
        ahbenr = self.r32(0x40021014)
        apb2enr = self.r32(0x40021018)

        # ADC1/2 -> DMA1_CH1 (0x40020008): CCR +0x00, CNDTR +0x04, CPAR +0x08, CMAR +0x0C
        dma1_ch1_ccr = self.r32(0x40020008)
        adc1_cr2 = self.r32(0x40012408)
        if (ahbenr & 0x01) and (apb2enr & (1 << 9)) and (dma1_ch1_ccr & 0x01) and (adc1_cr2 & 0x01) and (adc1_cr2 & (1 << 8)):
            cmar = self.r32(0x40020008 + 0x0C)
            cndtr = self.r32(0x40020008 + 0x04)
            if 0x20000000 <= cmar < 0x2000F800 and 0 < cndtr <= 256:
                # Physics: tip current only nonzero if heater is actually pulsed; zero-current ADC = 2048 (0x800)
                pb1_high = ((self.r32(0x40010C00 + 0x0C) & 0x02) != 0) or ((self.r32(0x40012C40) & 0xFFFF) > 0)
                curr_adc = (2048 + self.tip_curr_adc) if (self.tip_inserted and pb1_high and self.is_pb0_powered()) else 2048
                # Real hardware ADC1/ADC2 interleaved scan layout (16-byte / 4-word stride):
                #   ADC1 (lo16, 2 ch): chA -> 0x2000375e (TC1), chB -> 0x20003760 (TC2)
                #   ADC2 (hi16, 4 ch): NTC1 -> 0x200005c8, HandleID -> 0x20001e18, Curr -> 0x20003af8, NTC2 -> 0x20001e1a
                tool_model = self.r8(ADDR_TOOL_MODEL)
                tc_val = 0x0FFF if (not self.tip_inserted or (tool_model >= 5 and not self.is_pb0_powered())) else self.tip_tc_adc
                word1_hi = 2048 if (self.tip_inserted and self.is_pb0_powered()) else 0x0FFF
                quad = struct.pack(
                    "<HHHHHHHH",
                    tc_val, self.amb_ntc_adc,
                    tc_val, word1_hi,
                    tc_val, curr_adc,
                    tc_val, self.amb_ntc_adc,
                )
                buf = (quad * ((cndtr + 3) // 4))[:cndtr * 4]
                self.uc.mem_write(cmar, buf)

        # ADC3 -> DMA2_CH5 (0x40020458): writes 0x200005D0
        dma2_ch5_ccr = self.r32(0x40020458)
        adc3_cr2 = self.r32(0x40013C08)
        if (ahbenr & 0x02) and (apb2enr & (1 << 15)) and (dma2_ch5_ccr & 0x01) and (adc3_cr2 & 0x01) and (adc3_cr2 & (1 << 8)):
            cmar3 = self.r32(0x40020458 + 0x0C)
            cndtr3 = self.r32(0x40020458 + 0x04)
            if 0x20000000 <= cmar3 < 0x2000F800 and 0 < cndtr3 <= 2048:
                # Tip thermocouple / ID voltage:
                # During probe (g_tool_model >= 5), requires PB0 powered output HIGH!
                # Without tip inserted or without PB0 powered, open circuit 0xFFF.
                tool_model = self.r8(ADDR_TOOL_MODEL)
                if not self.tip_inserted:
                    tc_val = 0x0FFF
                    sense_val = 0x0FFF
                elif tool_model >= 5 and not self.is_pb0_powered():
                    tc_val = 0x0FFF
                    sense_val = 0x0FFF
                else:
                    tc_val = self.tip_tc_adc
                    sense_val = self.tip_tc_adc
                # Fill 1000 halfwords (500 channel pairs: sense_val, tc_val)
                n_half = min(cndtr3, 1000)
                pair3 = struct.pack("<HH", sense_val, tc_val)
                buf3 = (pair3 * ((n_half + 1) // 2))[:n_half * 2]
                self.uc.mem_write(cmar3, buf3)

                # Also mirror current ADC into ADC3 AWD / JEOC if enabled
                adc3_cr1 = self.r32(0x40013C04)
                if fire_irq and (adc3_cr1 & 0xA0) and self._nvic_irq_enabled(47):
                    self.sr_shadow[0x40013C00] = self.sr_shadow.get(0x40013C00, 0) | 0x06
                    self.w32(0x40013C00, self.sr_shadow[0x40013C00])  # EOC | JEOC
                    self.adc3_irq_count += 1
                    self._push_exception_frame(16 + 47)
                    return True
        return False

    def _nvic_irq_enabled(self, irq):
        return (self.nvic_iser[irq // 32] & (1 << (irq % 32))) != 0

    def _irq_unmasked(self):
        return (
            not self.exception_stack
            and self.uc.reg_read(UC_ARM_REG_PRIMASK) == 0
            and self.uc.reg_read(UC_ARM_REG_BASEPRI) == 0
        )

    def _run_slice(self, insns_budget=4000):
        pc = self._resume_pc if self._resume_pc is not None else self.uc.reg_read(UC_ARM_REG_PC) | 1
        self._resume_pc = None
        self.uc.emu_start(pc, 0, count=insns_budget)
        self.total_steps += insns_budget

    def _drain_exceptions(self, slice_insns=6000, max_rounds=32):
        rounds = 0
        while self.exception_stack and not self.stop_reason and rounds < max_rounds:
            rounds += 1
            self._run_slice(slice_insns)

    def _dispatch_pendsv_if_pending(self):
        icsr = self.r32(0xE000ED04)
        if (self._pendsv_pending or (icsr & (1 << 28))) and self._irq_unmasked():
            self._pendsv_pending = False
            self.w32(0xE000ED04, icsr & ~(1 << 28))
            self.pendsv_count += 1
            self._push_exception_frame(14)
            self._drain_exceptions()

    def step_ms(self, ms=1, insns_per_ms=10000):
        """Advance virtual time by ms milliseconds (SysTick + PendSV + TIM6 + TIM1 + ADC DMA)."""
        chunks = 8
        per_chunk = max(1000, insns_per_ms // chunks)
        for _ in range(ms):
            self.ms_elapsed += 1
            for _chunk in range(chunks):
                self._run_slice(per_chunk)
                if self.exception_stack:
                    self._drain_exceptions()
                if self.stop_reason:
                    return
                self._dispatch_pendsv_if_pending()

            # Fire SysTick (vec 15) if enabled and unmasked
            systick_ctrl = self.r32(0xE000E010)
            if ((systick_ctrl & 0x03) == 0x03 and self._irq_unmasked()
                    and self.ms_elapsed > self._systick_armed_ms):
                self.systick_count += 1
                self._push_exception_frame(15)
                self._drain_exceptions()
                if self.stop_reason:
                    return

            # Deliver PendSV if still pending
            self._dispatch_pendsv_if_pending()

            # TIM6 encoder poll IRQ (every 1ms if RCC/TIM6_CR1/TIM6_DIER/NVIC enabled)
            apb1enr = self.r32(0x4002101C)
            tim6_cr1 = self.r32(0x40001000)
            tim6_dier = self.r32(0x4000100C)
            if (apb1enr & (1 << 4)) and (tim6_cr1 & 1) and (tim6_dier & 1) and self._nvic_irq_enabled(54):
                if self._irq_unmasked():
                    self.sr_shadow[0x40001010] = self.sr_shadow.get(0x40001010, 0) | 1
                    self.w32(0x40001010, self.sr_shadow[0x40001010])  # UIF
                    self.tim6_count += 1
                    self._push_exception_frame(16 + 54)
                    self._drain_exceptions()
                    if self.stop_reason:
                        return

            # ADC DMA refresh (always update DMA memory when enabled), plus ADC3/TIM1 IRQs
            adc3_irq = self._deliver_dma_adc_samples(fire_irq=self._irq_unmasked())
            if adc3_irq:
                self._drain_exceptions()
                if self.stop_reason:
                    return

            # TIM1_UP (IRQ 25) & TIM1_CC (IRQ 27, CC3IF drives tip detection & thermocouple PID)
            apb2enr = self.r32(0x40021018)
            tim1_cr1 = self.r32(0x40012C00)
            tim1_dier = self.r32(0x40012C0C)
            if (apb2enr & (1 << 11)) and (tim1_cr1 & 1):
                if (tim1_dier & 0x01) and self._nvic_irq_enabled(25) and self._irq_unmasked():
                    self.sr_shadow[0x40012C10] = self.sr_shadow.get(0x40012C10, 0) | 0x01
                    self.w32(0x40012C10, self.sr_shadow[0x40012C10])
                    self._push_exception_frame(16 + 25)
                    self._drain_exceptions()
                    if self.stop_reason:
                        return
                if (tim1_dier & 0x08) and self._nvic_irq_enabled(27) and self._irq_unmasked():
                    self.sr_shadow[0x40012C10] = self.sr_shadow.get(0x40012C10, 0) | 0x08
                    self.w32(0x40012C10, self.sr_shadow[0x40012C10])  # CC3IF
                    self.tim1_cc_count += 1
                    self._push_exception_frame(16 + 27)
                    self._drain_exceptions()
                    if self.stop_reason:
                        return

    def boot(self, ms=1200):
        self._resume_pc = self.reset_pc | 1
        self.step_ms(ms)

    def rotate_encoder(self, direction=+1, detents=1):
        """
        Simulate real quadrature detent on PC11 (A) & PC10 (B) sampled by TIM6.
        TIM6 checks 4 consecutive low samples of PC11 then edges PC10 to emit +/-1.
        """
        b_level = 1 if direction > 0 else 0
        for _ in range(detents):
            # Rest high (6 ms)
            self.pc11_enc_a = 1
            self.pc10_enc_b = 1
            self.step_ms(8)
            # B settles before A falls, then A stays low >= 6 TIM6 ticks
            self.pc10_enc_b = b_level
            self.step_ms(4)
            self.pc11_enc_a = 0
            self.step_ms(10)
            # Release A, B back high
            self.pc11_enc_a = 1
            self.pc10_enc_b = 1
            self.step_ms(20)

    def short_press(self, hold_ms=80):
        self.pa15_pressed = True
        self.step_ms(hold_ms)
        self.pa15_pressed = False
        self.step_ms(120)

    def long_press(self, hold_ms=2200):
        self.pa15_pressed = True
        self.step_ms(hold_ms)
        self.pa15_pressed = False
        self.step_ms(120)


class FullSystemDifferentialTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if not os.path.exists(STOCK_BIN):
            raise unittest.SkipTest(f"Missing stock ROM: {STOCK_BIN}")
        if not os.path.exists(C_FW_BIN):
            raise unittest.SkipTest(f"Missing C binary: {C_FW_BIN}")
        cls.c_syms = load_nm_symbols(C_FW_NM)

    def _run_both(self, cfg_page=None, boot_ms=2600):
        stock = TC22BoardSim(STOCK_BIN, cfg_page=cfg_page)
        c_fw = TC22BoardSim(C_FW_BIN, cfg_page=cfg_page)
        stock.boot(boot_ms)
        c_fw.boot(boot_ms)
        return stock, c_fw

    def _assert_lcd_equal(self, stock, c_fw, screen):
        stock_frame = stock.wait_for_ui_frame()
        c_frame = c_fw.wait_for_ui_frame()
        differences = [i // 2 for i in range(0, len(stock_frame), 2)
                       if stock_frame[i:i + 2] != c_frame[i:i + 2]]
        if differences:
            xs = [i % 320 for i in differences]
            ys = [i // 320 for i in differences]
            self.fail(f"{screen}: {len(differences)} LCD pixels differ; "
                      f"bounds=({min(xs)}, {min(ys)})..({max(xs)}, {max(ys)}); "
                      f"first={list(zip(xs, ys))[:8]}")

    def _confirm_language(self, *boards):
        """Confirm the virgin selector in each VM and allow the Home redraw to finish."""
        for board in boards:
            is_stock = board.bin_path == STOCK_BIN
            lang_draw = 0x08036BFE if is_stock else self.c_syms["Splash_LangDraw"]
            self.assertEqual(board.r32(ADDR_SCREEN_DRAW) & ~1, lang_draw,
                             "Expected the virgin Language selector before confirmation")
            board.short_press(hold_ms=80)
            board.step_ms(1200)
            if is_stock:
                # Stock v1.28 always enters Theme 0 after the language selector.
                home_draw = 0x08034020
            else:
                # v1.31 selects the theme from g_sys_cfg[+0x10] (default 0xB1 = Graph).
                theme = board.r8(ADDR_SETTINGS + 0x10) & 0x0F
                home_draw = self.c_syms["UI_Theme1Draw" if theme else "UI_Theme0Draw"]
            self.assertEqual(board.r32(ADDR_SCREEN_DRAW) & ~1, home_draw,
                             "Language confirmation failed to reach Home")

    def test_01_boot_virgin_flash_and_rtos_scheduling(self):
        """Boot with blank 0x0800B800: settings defaults, tasks, SysTick UI tick, dry-run safety."""
        stock, c_fw = self._run_both(cfg_page=None, boot_ms=2600)

        # HardVER & BootVER populated from BKP
        self.assertEqual(stock.r16(ADDR_SETTINGS + 0x132), 0x012C)
        self.assertEqual(c_fw.r16(ADDR_SETTINGS + 0x132), 0x012C)

        # Settings magic/size 0x130, tool_model=5 (NO_TIP), active preset flags>>4 == 1
        self.assertEqual(stock.r32(ADDR_SETTINGS), 0x130)
        self.assertEqual(c_fw.r32(ADDR_SETTINGS), 0x130, "Settings_ResetDefaults did not populate 0x130 magic")
        self.assertEqual(stock.r8(ADDR_SETTINGS + 0x12C), 5)
        self.assertEqual(c_fw.r8(ADDR_SETTINGS + 0x12C), 5, "g_settings[0x12C] (saved tool model) != 5")

        # v1.31 deliberate defaults: Graph theme + Scalding Protection, plus the
        # +0x13 migration marker; stock v1.28 keeps 0x30 in the low configuration byte.
        self.assertEqual(stock.r8(ADDR_SETTINGS + 0x10), 0x30, "stock v1.28 +0x10 default changed")
        self.assertEqual(c_fw.r8(ADDR_SETTINGS + 0x10), 0xB1,
                         "v1.31 defaults missing (theme=Graph, shut_wake=1, scald=1)")
        self.assertEqual(c_fw.r8(ADDR_SETTINGS + 0x13), 0x31,
                         "v1.31 settings migration marker missing")

        # RTOS scheduler & SysTick must run and advance UI_TickInc (0x20003ACC)
        self.assertGreater(stock.pendsv_count, 50)
        self.assertGreater(c_fw.pendsv_count, 50, "PendSV context switches did not occur in C firmware")
        self.assertGreater(stock.r32(ADDR_UI_TICK_CNT), 100)
        self.assertGreater(c_fw.r32(ADDR_UI_TICK_CNT), 100, "SysTick did not call UI_TickInc() (0x20003ACC stuck)")

        # UI ticks/PendSV alone can advance while the kernel is corrupted.
        # Both images now use the recovered stock task and scheduler layout.
        for board in (stock, c_fw):
            self.assertEqual(board.r32(0x2000392C), 5, "Expected four application tasks plus idle")
            self.assertEqual(board.r32(0x20003948), 5, "Task creation counter diverged")
            self.assertGreater(board.r32(0x20003930), 100, "Kernel tick stopped")
            self.assertLessEqual(board.r32(0x20003950), 1, "Scheduler suspension leaked")
            self.assertNotEqual(board.r32(ADDR_SCREEN_DRAW), 0, "UI task never initialized")

        # Stock points at the unchanged empty-handle fallback. The earlier C
        # synthesized 350 C/calibration here, which was not stock behavior.
        for board in (stock, c_fw):
            self.assertEqual(board.r32(ADDR_PRESET_PTR), ADDR_DEFAULT_PRESET)
            self.assertEqual(board.r16(ADDR_DEFAULT_PRESET), 0)

        # Dry-run safety invariants
        self.assertEqual(c_fw.flash_writes, [], f"Dry-run attempted Flash writes: {c_fw.flash_writes}")
        self.assertFalse(c_fw.pb1_ever_high, "SAFETY FAIL: PB1 heater pin went HIGH in dry-run")
        self.assertFalse(c_fw.tim1_ccr4_nonzero, "SAFETY FAIL: TIM1->CCR4 became non-zero in dry-run")

    def test_02_boot_saved_cfg_full_304_byte_copy(self):
        """Boot with pre-existing valid 0x130 bytes at 0x0800B800: must copy all 304 bytes."""
        # Export valid 0x130-byte settings image from stock after virgin boot defaults
        stock_virgin = TC22BoardSim(STOCK_BIN, cfg_page=None)
        stock_virgin.boot(300)
        saved_cfg = bytearray(stock_virgin.uc.mem_read(ADDR_SETTINGS, 0x144))
        # Put recognizable preset 1..4 temperatures & tool_model=5 beyond offset 0x4C!
        struct.pack_into("<H", saved_cfg, 0x14 + 0x38 * 1, 333)
        struct.pack_into("<H", saved_cfg, 0x14 + 0x38 * 2, 344)
        saved_cfg[0x12C] = 5

        stock, c_fw = self._run_both(cfg_page=bytes(saved_cfg[:0x130]), boot_ms=600)
        self.assertEqual(stock.r16(ADDR_SETTINGS + 0x14 + 0x38), 333)
        self.assertEqual(c_fw.r16(ADDR_SETTINGS + 0x14 + 0x38), 333, "Board_InitFromBkp truncated copy before preset 1 (0x4C byte bug)")
        self.assertEqual(c_fw.r8(ADDR_SETTINGS + 0x12C), 5, "Board_InitFromBkp truncated copy before g_settings[0x12C]")

    def test_03_hw_peripherals_pb0_usart1_fan(self):
        """Verify Tool_SensorGpioInit (PB0=1, PB8), USART1 DMA/GPIO, and Fan TIM2->CCR4."""
        # Classic + scald-disabled settings: Backlight_SetLevel is only exercised
        # by the Theme 0 runtime draw path, and the tip must reach Run.
        stock, c_fw = self._run_both(cfg_page=classic_migrated_cfg(), boot_ms=2600)

        # PB0 must be output Push-Pull AND driven HIGH during no-tip probe (or initialized properly)
        c_crl = c_fw.r32(0x40010C00 + 0x00)
        s_crl = stock.r32(0x40010C00 + 0x00)
        self.assertNotEqual(s_crl & 0x3, 0)
        self.assertNotEqual(c_crl & 0x3, 0, "Tool_SensorGpioInit did not configure PB0 as output")
        # Check PB0 bit0 ODR during no-tip state
        self.assertEqual(c_fw.r32(0x40010C00 + 0x0C) & 0x1, 1, "PB0 not driven HIGH (0x0001U vs 0x0100U bug)")

        # Check Fan_SetPWM targets TIM2->CCR4 (0x40000040), not CCR2 (0x40000038)
        s_cr1 = stock.r32(0x40000000 + 0x00)
        c_cr1 = c_fw.r32(0x40000000 + 0x00)
        self.assertTrue(s_cr1 & 1)
        self.assertTrue(c_cr1 & 1, "TIM2 not enabled for Fan")
        # Enable fan flag if off just to check Fan_ControlStep / Fan_SetPWM register
        # Stock and C both gate Fan_ControlStep on g_fan_enabled at 0x20000572 (ADDR_SETTINGS + 0x142)
        fan_en_addr = self.c_syms.get("g_fan_enabled", ADDR_SETTINGS + 0x142)
        c_fw.uc.mem_write(fan_en_addr, b"\x01")
        c_fw.w32(ADDR_SETTINGS + 0x43, 0x32)  # safe nonzero
        # Set high ambient NTC ADC so fan runs >0%
        c_fw.amb_ntc_adc = 800
        c_fw.w32(0x40000038, 0xDEAD)
        c_fw.w32(0x40000040, 0xDEAD)
        c_fw.step_ms(120)
        self.assertEqual(c_fw.r32(0x40000038), 0xDEAD, "Fan_SetPWM wrote TIM2->CCR2 instead of CCR4!")
        self.assertNotEqual(c_fw.r32(0x40000040), 0xDEAD, "Fan_SetPWM did not update TIM2->CCR4 (0x40000040)")

        # Check USART1 initialized (PA9 AF_PP, USART1 CR1 UE|TE|RE, CR3 DMAT|DMAR)
        s_u_cr1 = stock.r32(0x40013800 + 0x0C)
        c_u_cr1 = c_fw.r32(0x40013800 + 0x0C)
        self.assertTrue((s_u_cr1 & 0x200C) == 0x200C)
        self.assertEqual(c_u_cr1 & 0x200C, 0x200C, "USART1 CR1 missing UE|TE|RE")
        self.assertNotEqual(c_fw.r32(0x40013800 + 0x08), 0, "USART1 BRR unconfigured (baud=0)")
        pa_crh = c_fw.r32(0x40010800 + 0x04)
        self.assertEqual((pa_crh >> 4) & 0xF, 0xB, "PA9 not configured as AF_PP for USART1 TX")
        self.assertNotEqual(c_fw.r32(0x40020044 + 0x08), 0, "DMA1_CH4 CPAR (USART1 TX) unconfigured")

        # Check Backlight TIM4_CH4 on PB9 (GPIOB_CRH bits[7:4] = 0xB AF_PP, TIM4 CCMR2/CCER/CCR4)
        self.assertEqual((c_fw.r32(0x40010C04) >> 4) & 0xF, 0xB, "PB9 not configured as AF_PP for TIM4_CH4 backlight")
        for off, label in (
            (0x00, "CR1"), (0x04, "CR2"), (0x18, "CCMR1"), (0x1C, "CCMR2"),
            (0x20, "CCER"), (0x28, "PSC"), (0x2C, "ARR"),
            (0x38, "CCR2"), (0x40, "CCR4"), (0x44, "BDTR"),
        ):
            self.assertEqual(c_fw.r32(0x40000800 + off), stock.r32(0x40000800 + off),
                             f"TIM4_{label} backlight mismatch vs stock")
        self.assertEqual(c_fw.r32(0x40000818), 0x0000, "TIM4_CCMR1 non-zero (must use CH4, not CH2)")
        self.assertEqual(c_fw.r32(0x4000081C), 0x6000, "TIM4_CCMR2 missing PWM1 config for CH4")
        self.assertEqual(c_fw.r32(0x40000820), 0x1000, "TIM4_CCER missing CC4E enable")
        self.assertGreater(c_fw.r32(0x40000840), 0, "TIM4_CCR4 backlight duty cycle is 0 after init")

        # Verify runtime Backlight_SetLevel writes TIM4->CCR4 (0x40000840), never CCR2 (0x40000838)
        self._confirm_language(stock, c_fw)
        for board in (stock, c_fw):
            board.w32(0x40000838, 0xDEAD)
            board.w32(0x40000840, 0xDEAD)
            board.tip_inserted = True
            board.tip_tc_adc = 1450
            board.step_ms(1200)
            board.wait_for_ui_frame()
        self.assertEqual(c_fw.r32(0x40000838), 0xDEAD, "Backlight_SetLevel wrote TIM4->CCR2 instead of CCR4!")
        self.assertNotEqual(c_fw.r32(0x40000840), 0xDEAD, "Backlight_SetLevel did not update TIM4->CCR4")
        self.assertEqual(c_fw.r32(0x40000840), stock.r32(0x40000840), "TIM4->CCR4 mismatch after Backlight_SetLevel")

    def test_04_tip_insertion_clears_e01_and_encoder_reacts(self):
        """Insert tip -> PB0-gated ADC probe clears E:01 to E:00; encoder +/- updates SET."""
        stock, c_fw = self._run_both(cfg_page=None, boot_ms=2200)
        self._confirm_language(stock, c_fw)

        # Initially no tip -> E:01
        self.assertEqual(stock.r8(ADDR_TOOL_MODEL), 5)
        self.assertEqual(c_fw.r8(ADDR_TOOL_MODEL), 5)
        self.assertTrue(stock.r8(ADDR_ERROR_FLAGS) & 1)
        self.assertTrue(c_fw.r8(ADDR_ERROR_FLAGS) & 1)

        # Now insert iron tip (TC245/TC210-like thermocouple ADC=1450)
        stock.tip_inserted = True
        stock.tip_tc_adc = 1450
        c_fw.tip_inserted = True
        c_fw.tip_tc_adc = 1450
        stock.step_ms(1200)
        c_fw.step_ms(1200)

        self.assertLess(stock.r8(ADDR_TOOL_MODEL), 5, "Stock failed to detect inserted tip in sim")
        self.assertLess(c_fw.r8(ADDR_TOOL_MODEL), 5, "C firmware stuck in TOOL_NO_TIP after tip insertion")
        self.assertEqual(stock.r8(ADDR_ERROR_FLAGS) & 1, 0)
        self.assertEqual(c_fw.r8(ADDR_ERROR_FLAGS) & 1, 0, "E:01 did not clear to E:00 on tip insertion")

        # Compare interpolated tip temperature (float at 0x20000E4C + 0x70 = 0x20000EBC, or int display)
        # Note: tip_tc_adc = 1450 corresponds to cal_pt[0] (~150C), NEVER 1450C raw ADC!
        c_tip_f = struct.unpack("<f", c_fw.uc.mem_read(ADDR_CTRL_STATE + 0x70, 4))[0]
        s_tip_f = struct.unpack("<f", stock.uc.mem_read(ADDR_CTRL_STATE + 0x70, 4))[0]
        self.assertLess(abs(c_tip_f - s_tip_f), 15.0, f"TC temp mismatch: C={c_tip_f:.1f} vs Stock={s_tip_f:.1f}")

        # Now rotate encoder CW and CCW -> SET temp must change!
        s_set_before = stock.r16(stock.r32(ADDR_PRESET_PTR))
        c_set_before = c_fw.r16(c_fw.r32(ADDR_PRESET_PTR))
        stock.rotate_encoder(+1, detents=2)
        c_fw.rotate_encoder(+1, detents=2)
        s_set_after = stock.r16(stock.r32(ADDR_PRESET_PTR))
        c_set_after = c_fw.r16(c_fw.r32(ADDR_PRESET_PTR))
        self.assertGreater(s_set_after, s_set_before, "Stock SET did not increase on encoder CW")
        self.assertGreater(c_set_after, c_set_before, "C firmware SET did not react to encoder CW")

        # Rotate back CCW
        c_fw.rotate_encoder(-1, detents=1)
        c_set_ccw = c_fw.r16(c_fw.r32(ADDR_PRESET_PTR))
        self.assertLess(c_set_ccw, c_set_after, "C firmware SET did not decrease on encoder CCW")

    def test_05_long_press_enters_valid_menu_no_rom_ptrs(self):
        """Long press PA15 enters settings menu (g_ui_mode=1) with C-flash handlers."""
        stock, c_fw = self._run_both(cfg_page=None, boot_ms=2200)
        self._confirm_language(stock, c_fw)

        # Test long press EVEN BEFORE tip insertion (matching user scenario 6!)
        stock.long_press(hold_ms=2200)
        c_fw.long_press(hold_ms=2200)

        # In C firmware, menu callback pointers must be inside C firmware ROM (never 0x0802xxxx stock gap / outside binary)
        self.assertEqual(stock.r8(ADDR_UI_MODE), 1, "Stock did not enter settings menu on long press")
        self.assertEqual(c_fw.r8(ADDR_UI_MODE), 1, "C firmware did not set g_ui_mode=1 on long press")

        menu_draw = c_fw.r32(ADDR_MENU_DRAW)
        menu_key = c_fw.r32(ADDR_MENU_KEY)
        c_rom_end = APP_BASE + len(c_fw.rom)
        self.assertTrue(APP_BASE <= menu_draw < c_rom_end, f"Bad menu_draw ptr {menu_draw:#x}")
        self.assertTrue(APP_BASE <= menu_key < c_rom_end, f"Bad menu_key ptr {menu_key:#x}")

        # Let menu render a frame & respond to encoder rotation without crashing
        writes_before = c_fw.lcd_writes
        c_fw.rotate_encoder(+1, detents=1)
        c_fw.step_ms(120)
        self.assertGreater(c_fw.lcd_writes, writes_before, "Menu screen did not redraw after entering/rotating")
        self.assertIsNone(c_fw.stop_reason, f"C firmware faulted in menu: {c_fw.stop_reason}")

    def test_06_delayed_tip_insertion_and_menu_roundtrip(self):
        """Both images retry tip detection and navigate Root -> About -> Root -> Home."""
        for image in (STOCK_BIN, C_FW_BIN):
            with self.subTest(image=os.path.basename(image)):
                board = TC22BoardSim(image, cfg_page=None, hard_ver=0x012C, boot_ver=0x0101)
                board.boot(2700)  # Empty across the 2-second detection retry.
                self.assertTrue(board.r8(ADDR_ERROR_FLAGS) & 1)
                self.assertTrue(board.is_pb0_powered())
                self.assertEqual(board.r32(ADDR_PRESET_PTR), ADDR_DEFAULT_PRESET)
                self.assertEqual(board.r16(ADDR_DEFAULT_PRESET), 0)
                board.tip_inserted = True
                board.tip_tc_adc = 1450
                board.step_ms(2600)
                self.assertEqual(board.r8(ADDR_ERROR_FLAGS) & 1, 0, "Delayed insertion stayed E:01")
                self.assertLess(board.r8(ADDR_TOOL_MODEL), 5)
                self._confirm_language(board)
                board.long_press()
                self.assertEqual(board.r8(ADDR_UI_MODE), 1)
                board.wait_for_ui_frame()
                self.assertEqual(board.r32(0x20001DEC), 0x200016F8, "Not in Root menu")
                self.assertEqual(board.r8(0x200016F8), 0)
                # The virgin settings reverse the encoder (settings +0x10 bit4),
                # so this physical waveform scrolls down with +1.
                # Let each redraw finish: stock ignores keys while dirty.
                for selected in range(1, 5):
                    board.rotate_encoder(+1, detents=1)
                    board.wait_for_ui_frame()
                    self.assertEqual(board.r8(0x200016F8), selected, "Root selection did not advance")
                board.short_press()
                board.wait_for_ui_frame()
                self.assertEqual(board.r32(0x20003AA4), 0x200016D4, "About dialog did not open")
                list_key = 0x0802AC90 if image == STOCK_BIN else self.c_syms["Menu_ListKeyHandler"]
                self.assertNotEqual(board.r32(ADDR_MENU_KEY) & ~1, list_key)
                board.long_press()
                board.wait_for_ui_frame()
                self.assertEqual(board.r8(ADDR_UI_MODE), 1, "Back skipped Root")
                self.assertEqual(board.r32(ADDR_MENU_KEY) & ~1, list_key)
                self.assertEqual(board.r32(0x20001DEC), 0x200016F8)
                board.long_press()
                board.wait_for_ui_frame()
                self.assertEqual(board.r8(ADDR_UI_MODE), 0, "Failed to exit Root to Home")
                self.assertIsNone(board.stop_reason)
                if image == C_FW_BIN:
                    self.assertEqual(board.flash_writes, [], "Dry-run attempted Flash writes")
                    self.assertFalse(board.pb1_ever_high, "Dry-run PB1 went HIGH")
                    self.assertFalse(board.tim1_ccr4_nonzero, "Dry-run CCR4 became non-zero")

    def test_07_lcd_framebuffer_e2e_parity(self):
        """End-to-end 8080 LCD framebuffer matches stock 1:1 across boot, Home, and Menu.

        v1.31 intentionally defaults to the Graph theme and rewords menus, so this
        parity check boots both images from an already-migrated Classic-theme
        settings block (theme 0, migration marker present) and confirms the
        language selector with the default Chinese UI. Theme 1, the reworded menus
        and the new dialog help are covered by tests/test_v131_ui.py.
        """
        stock, c_fw = self._run_both(cfg_page=classic_migrated_cfg(), boot_ms=2200)
        self._assert_lcd_equal(stock, c_fw, "Language")

        # Confirm the default language selection -> E:01 No Tool screen
        self._confirm_language(stock, c_fw)
        for board in (stock, c_fw):
            self.assertEqual(board.r8(ADDR_ERROR_FLAGS), 1)
            self.assertEqual(board.r8(ADDR_TOOL_STATE), 0,
                             "No-tool fault must hold Run instead of entering Sleep")
            self.assertEqual(board.r32(0x200015DC), 0)  # sleep timer
            self.assertEqual(board.r32(0x200015E0), 0)  # standby timer
        self._assert_lcd_equal(stock, c_fw, "No-Tool Home")

        # Insert T12 tip -> steady Home screen (Note: TIM1 heater PWM differs in dry-run,
        # so freeze power/PWM display comparison or compare Settings Menu Root directly)
        stock.long_press(hold_ms=2200)
        stock.step_ms(800)
        c_fw.long_press(hold_ms=2200)
        c_fw.step_ms(800)
        self.assertEqual(stock.r8(ADDR_UI_MODE), 1)
        self.assertEqual(c_fw.r8(ADDR_UI_MODE), 1)
        self._assert_lcd_equal(stock, c_fw, "Settings Menu Root")
        self.assertIsNone(c_fw.stop_reason, f"C firmware faulted: {c_fw.stop_reason}")


class ActiveHeatingBoard(TC22BoardSim):
    """Board model that delivers ADC3 power samples and CC4 window interrupts.

    The stock ADC3 scan is channel 3 then channel 0: the DMA buffer at
    0x200005D0 holds (vbus, tip current) halfword pairs consumed by
    ADC_ProcessDmaWindow. TIM1 CC4 (IRQ 27) runs that processing; CC3 only
    runs the thermocouple/sample path. The DMA counter is advanced between the
    update and compare interrupts so the computed RMS window is non-empty.
    """

    def __init__(self, *args, **kwargs):
        super().__init__(*args, **kwargs)
        self.power_cndtr = 1000
        self.power_vbus_adc = 1875   # ~24.1 V after stock's 16x scale
        self.power_current_adc = 3000  # 1098 mA after the 1500/4096 conversion

    def _deliver_dma_adc_samples(self, fire_irq=True):
        result = super()._deliver_dma_adc_samples(fire_irq)
        dma2 = 0x40020458
        if self.r32(dma2) & 1:
            base = self.r32(dma2 + 0x0C)
            if 0x20000000 <= base < 0x2000F800:
                pair = struct.pack("<HH", self.power_vbus_adc, self.power_current_adc)
                self.uc.mem_write(base, pair * 500)
        return result

    def _fire_cc4(self):
        if not (self.r32(0x40012C0C) & 0x10):
            return
        if not self._nvic_irq_enabled(27) or not self._irq_unmasked():
            return
        # TIMx SR is rc_w0: raise the shadow before writing, as step_ms does.
        sr = self.sr_shadow.get(0x40012C10, 0) | 0x10
        self.sr_shadow[0x40012C10] = sr
        self.w32(0x40012C10, sr)
        self.tim1_cc_count += 1
        self._push_exception_frame(16 + 27)
        self._drain_exceptions()

    def active_step(self):
        cnd = self.power_cndtr
        self.w32(0x4002045C, cnd)
        self.step_ms(1)
        nxt = cnd - 10
        if nxt <= 2:
            nxt = 1000
        self.w32(0x4002045C, nxt)
        self._fire_cc4()
        self.power_cndtr = nxt


class NormalBuildControlParityTests(unittest.TestCase):
    """Active closed-loop heating parity for the normal (heater-enabled) image."""

    @classmethod
    def setUpClass(cls):
        if not os.path.exists(STOCK_BIN):
            raise unittest.SkipTest(f"Missing stock ROM: {STOCK_BIN}")
        if not os.path.exists(NORMAL_FW_BIN):
            raise unittest.SkipTest(f"Missing normal C firmware: {NORMAL_FW_BIN}")

    def _run_active(self):
        # v1.31 defaults enable Scalding Protection; this closed-loop parity test
        # requires Run, so boot both images from a Classic/scald-disabled block.
        cfg = classic_migrated_cfg()
        stock = ActiveHeatingBoard(STOCK_BIN, cfg_page=cfg)
        c_fw = ActiveHeatingBoard(NORMAL_FW_BIN, cfg_page=cfg)
        for board in (stock, c_fw):
            board.pb6_tilt = 1  # in-hand; tilt wake is asserted
            board.boot(2200)
            board.tip_inserted = True
            board.tip_tc_adc = 1450
        for _ in range(4):
            stock.step_ms(250)
            c_fw.step_ms(250)
        for _ in range(160):
            stock.active_step()
            c_fw.active_step()
        return stock, c_fw

    @staticmethod
    def _control_snapshot(board):
        master = board.r32(0x20000E4C)
        return {
            "model": board.r8(ADDR_TOOL_MODEL),
            "state": board.r8(ADDR_TOOL_STATE),
            "error": board.r8(ADDR_ERROR_FLAGS),
            "limit": board.r16(0x20000EA4),
            "duty_req": board.r32(0x20000EB4),
            "prev_duty": board.r16(0x20000EB2),
            "pwm_ccr4": board.r32(0x40012C40) & 0xFFFF,
            "current_ma": board.r16(0x20000E02),
            "raw_current": board.r16(0x20000E00),
            "vin_mv": board.r16(0x20000DFC),
            "rms_power": board.r16(0x20000E0C),
            "tip_temp_bits": bytes(board.uc.mem_read(0x20000EC4, 4)),
            "target_bits": bytes(board.uc.mem_read(0x20000EC8, 4)),
        }

    def test_00_adc3_awd_rcc_and_idle_window_parity(self):
        """ADC3 AWD thresholds, RCC_BDCR/CFGR, and idle DMA window must match stock."""
        regs = (
            ("RCC_CR", 0x40021000),
            ("RCC_CFGR", 0x40021004),
            ("RCC_AHBENR", 0x40021014),
            ("RCC_APB2ENR", 0x40021018),
            ("RCC_APB1ENR", 0x4002101C),
            ("RCC_BDCR", 0x40021020),
            ("ADC3_CR1", 0x40013C04),
            ("ADC3_CR2", 0x40013C08),
            ("ADC3_HTR", 0x40013C24),
            ("ADC3_LTR", 0x40013C28),
            ("DMA2_CH5_CCR", 0x40020458),
            ("DMA2_CH5_CPAR", 0x40020460),
            ("DMA2_CH5_CMAR", 0x40020464),
            ("TIM6_CR1", 0x40001000),
            ("TIM6_DIER", 0x4000100C),
            ("NVIC_ISER0", 0xE000E100),
            ("NVIC_ISER1", 0xE000E104),
        )

        class AwdParityBoard(ActiveHeatingBoard):
            def __init__(self, bin_path, bkp_dr5):
                self.bkp_dr5 = bkp_dr5
                self.awd_trips = 0
                self.pulse_windows = 0
                super().__init__(bin_path, hard_ver=300)

            def _init_peripherals(self):
                super()._init_peripherals()
                self.w32(0x40006C14, self.bkp_dr5)

            def _deliver_dma_adc_samples(self, fire_irq=True):
                res = super()._deliver_dma_adc_samples(fire_irq=fire_irq)
                bi_dir = self.r8(0x20000568)
                pb1 = (self.r32(0x40010C0C) & 0x2) != 0
                ccr1 = self.r32(0x40012C34)
                ccer = self.r32(0x40012C20)
                pulse = (ccr1 > 0 and (ccer & 1) and pb1) or (self.r8(0x20000573) != 0)
                if pulse:
                    self.pulse_windows += 1
                sample_i = (2450 if pulse else 2048) if bi_dir else (1200 if pulse else 20)
                buf = bytearray(self.uc.mem_read(ADDR_ADC3_BUF, 2000))
                for k in range(500):
                    struct.pack_into("<HH", buf, k * 4, 1875, sample_i)
                self.uc.mem_write(ADDR_ADC3_BUF, bytes(buf))

                apb2enr = self.r32(0x40021018)
                cr1 = self.r32(0x40013C04)
                cr2 = self.r32(0x40013C08)
                if (apb2enr & (1 << 15)) and (cr2 & 1) and (cr1 & (1 << 23)):
                    htr = self.r32(0x40013C24) & 0xFFF
                    ltr = self.r32(0x40013C28) & 0xFFF
                    if sample_i < ltr or sample_i > htr:
                        self.awd_trips += 1
                        self.sr_shadow[0x40013C00] = self.sr_shadow.get(0x40013C00, 0) | 1
                        self.w32(0x40013C00, self.sr_shadow[0x40013C00])
                        if fire_irq and (cr1 & (1 << 6)) and self._nvic_irq_enabled(47):
                            self._push_exception_frame(16 + 47)
                            return True
                return res

        for dr5, exp_htr, exp_ltr in ((0x012C, 0x0AAA, 0x0000), (0x8096, 0x0AA9, 0x0555)):
            s = AwdParityBoard(STOCK_BIN, dr5)
            c = AwdParityBoard(NORMAL_FW_BIN, dr5)
            s.boot(1200)
            c.boot(1200)
            # v1.32 USB debug deliberately adds the USBFS clock: CFGR
            # USBFSPSC=2 (PLL/2.5 = 48 MHz) and AHBENR.USBFSEN. Mask only those
            # two fields; every other RCC bit must still match stock.
            usb_masks = {0x40021004: ~(3 << 22) & 0xFFFFFFFF,
                         0x40021014: ~(1 << 12) & 0xFFFFFFFF,
                         0x4002101C: ~(1 << 23) & 0xFFFFFFFF}
            for name, addr in regs:
                mask = usb_masks.get(addr, 0xFFFFFFFF)
                self.assertEqual(
                    c.r32(addr) & mask, s.r32(addr) & mask,
                    f"DR5=0x{dr5:04X} {name} mismatch: c=0x{c.r32(addr):08X} stock=0x{s.r32(addr):08X}",
                )
            usbd_active = (c.r32(0x4002101C) & (1 << 23)) != 0
            if usbd_active:
                self.assertEqual((c.r32(0x40021004) >> 22) & 3, 2,
                                 "active USBD must use PLL/2.5")
                self.assertEqual(c.r32(0x40021014) & (1 << 12), 0,
                                 "USBD must not enable the CL-only USBFS AHB clock")
            else:
                self.assertEqual((c.r32(0x40021004) >> 22) & 3, 0,
                                 "USBD prescaler set while USBD is inactive")
            self.assertEqual((s.r32(0x40021004) >> 22) & 3, 0,
                             "stock v1.28 has no USB clock prescaler")
            self.assertEqual(s.r32(0x4002101C) & (1 << 23), 0,
                             "stock v1.28 does not enable USBD")
            self.assertEqual(c.r32(0x40013C24), exp_htr)
            self.assertEqual(c.r32(0x40013C28), exp_ltr)

            # Tip inserted + active heating under live ADC3 AWD checking
            s.tip_inserted = True
            c.tip_inserted = True
            s.step_ms(500)
            c.step_ms(500)
            for _ in range(5):
                s.active_step()
                c.active_step()
            self.assertEqual(s.awd_trips, 0)
            self.assertEqual(c.awd_trips, 0)
            self.assertEqual(c.r8(0x20000DF4), 0)
            self.assertEqual(c.r8(ADDR_ERROR_FLAGS), 0)
            self.assertEqual(c.pulse_windows, s.pulse_windows)
            self.assertGreater(c.pulse_windows, 0)
            self.assertEqual(c.r8(ADDR_TOOL_MODEL), s.r8(ADDR_TOOL_MODEL))

        # Idle duty==0 window with default 3000 current raw must leave 0x20000E06 == 0
        si = ActiveHeatingBoard(STOCK_BIN)
        ci = ActiveHeatingBoard(NORMAL_FW_BIN)
        si.boot(1200)
        ci.boot(1200)
        si.active_step()
        ci.active_step()
        self.assertEqual(si.r16(ADDR_CURR_MA), 0)
        self.assertEqual(ci.r16(ADDR_CURR_MA), 0)

    def test_01_active_closed_loop_power_parity(self):
        """Closed-loop heat with ADC3/CC4 bursts: stock and normal image must agree."""
        stock, c_fw = self._run_active()
        for board in (stock, c_fw):
            self.assertIsNone(board.stop_reason, f"Firmware faulted: {board.stop_reason}")
            self.assertLess(board.r8(ADDR_TOOL_MODEL), 5, "Tip was not detected")
            self.assertEqual(board.r8(ADDR_TOOL_STATE), 0, "Tool did not enter Run")
            self.assertEqual(board.r8(ADDR_ERROR_FLAGS), 0,
                             f"Unexpected error flags 0x{board.r8(ADDR_ERROR_FLAGS):02x}")
            self.assertTrue(board.pb1_ever_high, "PB1 heater gate never went HIGH")
            self.assertTrue(board.tim1_ccr4_nonzero, "TIM1 CCR4 never became non-zero")

        s = self._control_snapshot(stock)
        c = self._control_snapshot(c_fw)
        for key in s:
            self.assertEqual(c[key], s[key], f"Active-heating control mismatch at {key}")
        self.assertGreater(s["limit"], 50, "Power limit collapsed to the 5% floor")
        self.assertGreater(s["pwm_ccr4"], 0, "Heater PWM is off")
        self.assertGreater(s["duty_req"], 900, "PID did not request heating")
        self.assertGreater(struct.unpack("<f", s["target_bits"])[0], 300.0)

        # The earlier reconstruction divided two stock divisors by ten. That
        # produced 0/5% limit transients while stock held the preset max.
        for board in (stock, c_fw):
            self.assertEqual(board.r16(0x20000EA4), 950)


if __name__ == "__main__":
    unittest.main(verbosity=2)
