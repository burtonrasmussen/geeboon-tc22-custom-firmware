#!/usr/bin/env python3
"""
Differential ARM Emulator Test Harness (see reconstruction/requirements.txt)
Compares stock TC22 v1.28 Thumb-2 functions against arm-none-eabi-gcc compiled C functions.
"""

from emulator_guard import require_correct_thumb_execution

import os
import struct
import subprocess
import sys
import tempfile

from unicorn import Uc, UC_ARCH_ARM, UC_MODE_THUMB, UC_MODE_MCLASS, UC_HOOK_CODE, UC_HOOK_MEM_WRITE
from unicorn.arm_const import (
    UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3,
    UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_CPSR,
    UC_CPU_ARM_CORTEX_M3,
)

_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
_TOOLCHAIN = os.environ.get(
    "TC22_TOOLCHAIN",
    os.path.join(_ROOT, "tools", "toolchain", "gcc-arm-none-eabi-9-2019-q4-major", "bin"),
)
ARM_GCC = os.path.join(_TOOLCHAIN, "arm-none-eabi-gcc")
ARM_NM = os.path.join(_TOOLCHAIN, "arm-none-eabi-nm")
ARM_OBJCOPY = os.path.join(_TOOLCHAIN, "arm-none-eabi-objcopy")
STOCK_BIN = "firmware/stock/TC24_TC22_1.28_20260509.bin"

FLASH_BASE = 0x0800C000
C_CODE_BASE = 0x08080000
SRAM_BASE = 0x20000000
SRAM_SIZE = 0x10000  # 64 KB
SENTINEL_LR = 0x080FF001

G_PID_ADDR = 0x200002E0
G_PID_SIZE = 0x150
G_SETTINGS_ADDR = 0x20000430
G_MASTER_ADDR = 0x20000E4C
G_MASTER_SIZE = 0x724


def init_uc_with_stock(*, mclass=False):
    with open(STOCK_BIN, "rb") as f:
        fw = f.read()

    require_correct_thumb_execution()
    uc = Uc(UC_ARCH_ARM, UC_MODE_THUMB | (UC_MODE_MCLASS if mclass else 0))
    uc.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_M3)
    uc.mem_map(0x08000000, 0x100000)   # 1 MB flash/test code space
    uc.mem_map(SRAM_BASE, SRAM_SIZE)   # 64 KB SRAM
    uc.mem_map(0x40000000, 0x100000)   # Peripherals (RCC, GPIO, TIM, ADC, FLASH, etc.)
    uc.mem_map(0xE0000000, 0x100000)   # Core peripherals (SCB, NVIC, SysTick)

    uc.mem_write(FLASH_BASE, fw)

    # Boot from Reset_Handler to main() to initialize SRAM (.data/.bss/NTC LUT)
    reset_handler = struct.unpack_from("<I", fw, 4)[0]
    sp_init = struct.unpack_from("<I", fw, 0)[0]
    uc.reg_write(UC_ARM_REG_SP, sp_init)

    # Minimal RCC ready flags in case SystemInit polls HSE/PLL/etc.
    uc.mem_write(0x40021000, struct.pack("<II", 0x03030003, 0x0000000A))

    main_addr = 0x080363D8
    uc.emu_start(reset_handler | 1, main_addr, timeout=2000000, count=200000)
    return uc


def compile_c_for_uc(c_files, extra_c_code="", *, extra_cflags=()):
    with tempfile.TemporaryDirectory() as td:
        ld_path = os.path.join(td, "test.ld")
        with open(ld_path, "w") as f:
            f.write(f"""
MEMORY {{
  FLASH (rx) : ORIGIN = 0x{C_CODE_BASE:08X}, LENGTH = 64K
  RAM  (rwx): ORIGIN = 0x20008000, LENGTH = 16K
}}
SECTIONS {{
  .text : {{ *(.text*) *(.rodata*) }} > FLASH
  .data : {{ *(.data*) }} > RAM AT > FLASH
  .bss  : {{ *(.bss*) *(COMMON) }} > RAM
}}
""")
        srcs = list(c_files)
        if extra_c_code:
            stub_path = os.path.join(td, "stubs.c")
            with open(stub_path, "w") as f:
                f.write(extra_c_code)
            srcs.append(stub_path)

        elf_path = os.path.join(td, "test.elf")
        bin_path = os.path.join(td, "test.bin")
        cmd = [
            ARM_GCC, "-mcpu=cortex-m3", "-mthumb", "-O2", "-ffreestanding",
            "-Isrc", "-T", ld_path, "-nostdlib", *extra_cflags,
            *srcs, "-lgcc", "-o", elf_path
        ]
        res = subprocess.run(cmd, capture_output=True, text=True)
        if res.returncode != 0:
            raise RuntimeError(f"Compile failed:\n{res.stderr}")

        subprocess.run([ARM_OBJCOPY, "-O", "binary", elf_path, bin_path], check=True)
        nm_out = subprocess.check_output([ARM_NM, elf_path], text=True)
        syms = {}
        for line in nm_out.splitlines():
            parts = line.split()
            if len(parts) >= 3:
                syms[parts[2]] = int(parts[0], 16)
        with open(bin_path, "rb") as f:
            c_bin = f.read()
        return c_bin, syms


def call_thumb(uc, addr, r0=0, r1=0, r2=0, r3=0, sp=0x20003F00, hooks=None):
    uc.reg_write(UC_ARM_REG_R0, r0 & 0xFFFFFFFF)
    uc.reg_write(UC_ARM_REG_R1, r1 & 0xFFFFFFFF)
    uc.reg_write(UC_ARM_REG_R2, r2 & 0xFFFFFFFF)
    uc.reg_write(UC_ARM_REG_R3, r3 & 0xFFFFFFFF)
    uc.reg_write(UC_ARM_REG_SP, sp)
    uc.reg_write(UC_ARM_REG_LR, SENTINEL_LR)
    uc.emu_start(addr | 1, SENTINEL_LR & ~1, timeout=1000000, count=200000)
    return uc.reg_read(UC_ARM_REG_R0)


def test_ntc_raw_to_temp():
    print("Testing NTC_RawToTemp (0x08032ACC vs src/adc_cal.c)...")
    uc = init_uc_with_stock()
    sram_snap = bytes(uc.mem_read(SRAM_BASE, SRAM_SIZE))

    c_bin, syms = compile_c_for_uc(["src/adc_cal.c"], """
void RCC_AHBPeriphClockCmd(unsigned a, unsigned char b) {}
void RCC_APB2PeriphClockCmd(unsigned a, unsigned char b) {}
void RCC_ADCCLKConfig(unsigned a) {}
void GPIO_Init(unsigned a, const void *b) {}
unsigned char GPIO_ReadInputDataBit(unsigned a, unsigned short b) { return 0; }
void GPIO_SetBits(unsigned a, unsigned short b) {}
void GPIO_WriteBit(unsigned a, unsigned short b, unsigned char c) {}
void ADC_Init(unsigned a, const void *b) {}
void ADC_Cmd(unsigned a, unsigned char b) {}
void ADC_DMACmd(unsigned a, unsigned char b) {}
void ADC_ResetCalibration(unsigned a) {}
unsigned char ADC_GetResetCalibrationStatus(unsigned a) { return 0; }
void ADC_StartCalibration(unsigned a) {}
unsigned char ADC_GetCalibrationStatus(unsigned a) { return 0; }
void ADC_SoftwareStartConvCmd(unsigned a, unsigned char b) {}
void ADC_RegularChannelConfig(unsigned a, unsigned char b, unsigned char c, unsigned char d) {}
void ADC_ExternalTrigConvCmd(unsigned a, unsigned char b) {}
void ADC_TempSensorVrefintCmd(unsigned char a) {}
void DMA_DeInit(unsigned a) {}
void DMA_Init(unsigned a, const void *b) {}
void DMA_Cmd(unsigned a, unsigned char b) {}
void Sort_U16(volatile unsigned short *a, unsigned short b) {}
unsigned int Sum_U16(const volatile unsigned short *a, unsigned short b) { return 0; }
""")
    uc.mem_write(C_CODE_BASE, c_bin)
    c_fn = syms["NTC_RawToTemp"]

    mismatches = 0
    for raw in range(0, 4096, 17):
        uc.mem_write(SRAM_BASE, sram_snap)
        r_stock = call_thumb(uc, 0x08032ACC, r0=raw)
        s_stock = struct.unpack("<h", struct.pack("<H", r_stock & 0xFFFF))[0]

        uc.mem_write(SRAM_BASE, sram_snap)
        r_c = call_thumb(uc, c_fn, r0=raw)
        s_c = struct.unpack("<h", struct.pack("<H", r_c & 0xFFFF))[0]

        if s_stock != s_c:
            print(f"  MISMATCH raw={raw}: stock={s_stock}, c={s_c}")
            mismatches += 1
            if mismatches >= 5:
                break
    assert mismatches == 0, f"NTC_RawToTemp had {mismatches} mismatches"
    print("  PASS: NTC_RawToTemp matched all 241 swept inputs!")


def test_pid_compute():
    print("Testing PID_Compute (0x0802E966 vs src/pid.c)...")
    uc = init_uc_with_stock()
    sram_snap = bytes(uc.mem_read(SRAM_BASE, SRAM_SIZE))

    c_bin, syms = compile_c_for_uc(["src/pid.c"], """
void *tc22_memcpy_stub(void *d, const void *s, unsigned n) { return d; }
unsigned short Thermocouple_ReadFiltered(void) { return 0; }
void Heater_SetPWM(unsigned short duty) {}
""")
    uc.mem_write(C_CODE_BASE, c_bin)
    c_fn = syms["PID_Compute"]

    test_cases = [
        (25.0, 350.0, 0, 0),
        (349.5, 350.0, 0, 0),
        (350.0, 350.0, 0, 0),
        (355.0, 350.0, 0, 0),
        (100.0, 350.0, 1, 0),
        (200.0, 350.0, 0, 1),
    ]
    mismatches = 0
    for raw_t, sp_t, hold, reset in test_cases:
        # Prepare a clean g_pid state
        pid_init = bytearray(G_PID_SIZE)
        pid_init[0x07] = reset
        pid_init[0x08] = hold
        pid_init[0x09] = 1
        struct.pack_into("<f", pid_init, 0x10, raw_t)
        struct.pack_into("<f", pid_init, 0x14, 0.0)
        struct.pack_into("<f", pid_init, 0x24, 0.02)
        struct.pack_into("<f", pid_init, 0x28, sp_t)
        struct.pack_into("<f", pid_init, 0x30, 0.5)
        struct.pack_into("<f", pid_init, 0x34, 10.0)
        struct.pack_into("<f", pid_init, 0x38, 1000.0)
        struct.pack_into("<f", pid_init, 0x3C, 1.0)
        struct.pack_into("<f", pid_init, 0x40, 0.0)
        struct.pack_into("<f", pid_init, 0x44, 1.0)
        struct.pack_into("<f", pid_init, 0x5C, 0.5)
        struct.pack_into("<f", pid_init, 0x60, 18.0)
        struct.pack_into("<f", pid_init, 0x64, 5.0)
        struct.pack_into("<f", pid_init, 0x68, 0.5)
        struct.pack_into("<f", pid_init, 0x6C, 0.1)
        struct.pack_into("<f", pid_init, 0x70, 50.0)

        uc.mem_write(SRAM_BASE, sram_snap)
        uc.mem_write(G_PID_ADDR, bytes(pid_init))
        call_thumb(uc, 0x0802E966)
        out_stock = uc.mem_read(G_PID_ADDR, G_PID_SIZE)

        uc.mem_write(SRAM_BASE, sram_snap)
        uc.mem_write(G_PID_ADDR, bytes(pid_init))
        call_thumb(uc, c_fn)
        out_c = uc.mem_read(G_PID_ADDR, G_PID_SIZE)

        s_out, s_q = struct.unpack_from("<fi", out_stock, 0x1C)
        c_out, c_q = struct.unpack_from("<fi", out_c, 0x1C)
        if abs(s_out - c_out) > 1e-3 or s_q != c_q:
            print(f"  MISMATCH (raw={raw_t}, sp={sp_t}, hold={hold}, rst={reset}): "
                  f"stock=(out={s_out:.4f}, q={s_q}) vs c=(out={c_out:.4f}, q={c_q})")
            mismatches += 1
    assert mismatches == 0, f"PID_Compute had {mismatches} mismatches"
    print(f"  PASS: PID_Compute matched all {len(test_cases)} test cases!")


def test_adc_calc_rms_power():
    print("Testing ADC_CalcRmsPower (0x08031E4C vs src/adc_power.c)...")
    uc = init_uc_with_stock()
    sram_snap = bytes(uc.mem_read(SRAM_BASE, SRAM_SIZE))

    c_bin, syms = compile_c_for_uc(["src/adc_power.c"], """
unsigned short DMA_GetCurrDataCounter(unsigned int ch) { return 0; }
void Sort_U16(volatile unsigned short *a, unsigned short l) {}
void Heater_EmergencyOff(unsigned char v) { (void)v; }
""")
    uc.mem_write(C_CODE_BASE, c_bin)
    c_fn = syms["ADC_CalcRmsPower"]

    # Populate DMA buffer at 0x200005D0 (500 x 2 x uint16_t) + calibration/preset
    dma_buf = bytearray(500 * 4)
    for i in range(500):
        struct.pack_into("<HH", dma_buf, i * 4, (i * 7 + 100) & 0xFFF, (i * 11 + 200) & 0xFFF)

    def setup_rms_mem():
        uc.mem_write(SRAM_BASE, sram_snap)
        uc.mem_write(0x200005D0, bytes(dma_buf))
        uc.mem_write(0x200005D0 + 0x842, struct.pack("<H", 2048))
        uc.mem_write(0x20000560 + 6, struct.pack("<HB", 5000, 0))
        uc.mem_write(0x20000573, bytes([11]))
        # Point g_preset_cfg (0x200015D4) to a dummy preset at 0x20007000 with pid_freq_hz=50 at +0x1C
        uc.mem_write(0x200015D4, struct.pack("<I", 0x20007000))
        uc.mem_write(0x20007000 + 0x1C, struct.pack("<H", 50))

    cases = [(0, 10), (10, 50), (490, 10), (0, 0), (100, 250)]
    mismatches = 0
    for s_idx, e_idx in cases:
        setup_rms_mem()
        r_stock = call_thumb(uc, 0x08031E4C, r0=s_idx, r1=e_idx) & 0xFFFF

        setup_rms_mem()
        r_c = call_thumb(uc, c_fn, r0=s_idx, r1=e_idx) & 0xFFFF

        if r_stock != r_c:
            print(f"  MISMATCH ({s_idx}, {e_idx}): stock={r_stock} vs c={r_c}")
            mismatches += 1

    # Stock uses UMLAL with the current-scale magic preloaded, so the 64-bit
    # product carries a +magic constant before each >>42/>>43. Exercise small
    # raw currents where that extra count changes the truncated result.
    rounding_cases = 0
    for raw_v, raw_i, bidir, iscale in (
            (100, 1, 1, 1500), (100, 2047, 1, 1500), (100, 0, 1, 1500),
            (100, 1, 0, 1500), (100, 2047, 0, 1500), (0x800, 1, 1, 3000),
            (0x800, 4095, 0, 4095), (50, 3, 1, 1024)):
        for s_idx, e_idx in ((0, 1), (0, 5), (0, 10)):
            uc.mem_write(SRAM_BASE, sram_snap)
            uc.mem_write(0x200005D0, struct.pack("<HH", raw_v, raw_i) * 500)
            uc.mem_write(0x200005D0 + 0x842, struct.pack("<H", 2048))
            uc.mem_write(0x20000560 + 6, struct.pack("<HB", iscale, bidir))
            uc.mem_write(0x20000573, bytes([16]))
            uc.mem_write(0x200015D4, struct.pack("<I", 0x20007000))
            uc.mem_write(0x20007000 + 0x1C, struct.pack("<H", 50))
            s_rms = call_thumb(uc, 0x08031E4C, r0=s_idx, r1=e_idx) & 0xFFFF

            uc.mem_write(SRAM_BASE, sram_snap)
            uc.mem_write(0x200005D0, struct.pack("<HH", raw_v, raw_i) * 500)
            uc.mem_write(0x200005D0 + 0x842, struct.pack("<H", 2048))
            uc.mem_write(0x20000560 + 6, struct.pack("<HB", iscale, bidir))
            uc.mem_write(0x20000573, bytes([16]))
            uc.mem_write(0x200015D4, struct.pack("<I", 0x20007000))
            uc.mem_write(0x20007000 + 0x1C, struct.pack("<H", 50))
            c_rms = call_thumb(uc, c_fn, r0=s_idx, r1=e_idx) & 0xFFFF
            if s_rms != c_rms:
                print(f"  MISMATCH rounding raw=({raw_v},{raw_i}) bidir={bidir} "
                      f"scale={iscale} window=({s_idx},{e_idx}): {s_rms} vs {c_rms}")
                mismatches += 1
            rounding_cases += 1
    assert mismatches == 0, f"ADC_CalcRmsPower had {mismatches} mismatches"
    print(f"  PASS: ADC_CalcRmsPower matched {len(cases)} window + "
          f"{rounding_cases} rounding cases!")



def test_adc_power_telemetry():
    print("Testing ADC_ProcessDmaWindow / ADC_CalcAvgCurrent / ADC_ConvertCurrentMa / Filter_U16...")
    uc = init_uc_with_stock(mclass=True)
    sram_snap = bytes(uc.mem_read(SRAM_BASE, SRAM_SIZE))

    # DMA/Sort are shared stock helpers so this fixture isolates the ADC
    # arithmetic and memory effects under test. ADC_ConvertCurrentMa and
    # Filter_U16 are compiled from src/adc_power.c and compared directly.
    stubs = """
unsigned short DMA_GetCurrDataCounter(unsigned int ch) {
    return ((unsigned short (*)(unsigned int))0x08032a93)(ch);
}
void Sort_U16(volatile unsigned short *a, unsigned short l) {
    ((void (*)(volatile unsigned short *, unsigned short))0x080326d5)(a, l);
}
void Heater_EmergencyOff(unsigned char v) { (void)v; }
"""
    c_bin, syms = compile_c_for_uc(["src/adc_power.c"], stubs)
    uc.mem_write(C_CODE_BASE, c_bin)

    def setup(*, rem=1000, hist_idx=0, freq=50, vscale=16, iscale=1500,
              bidir=0, zero=2048, duty=1000, limit=950, pattern=0,
              acc_v=0, acc_i=0, cnt=0):
        uc.mem_write(SRAM_BASE, sram_snap)
        buf = bytearray(0xA00)
        for i in range(500):
            struct.pack_into("<HH", buf, i * 4,
                             (i * 7 + 100 + pattern * 13) & 0xFFF,
                             (i * 11 + 200 + pattern * 17) & 0xFFF)
        for i in range(10):
            struct.pack_into("<H", buf, 0x84C + i * 2, 100 + i * 7)
            struct.pack_into("<H", buf, 0x860 + i * 2, 10 + i * 11)
            struct.pack_into("<H", buf, 0x7D0 + i * 2, 200 + i * 3)
            struct.pack_into("<H", buf, 0x7E4 + i * 2, 300 + i * 5)
            struct.pack_into("<H", buf, 0x7F8 + i * 2, 400 + i * 2)
        struct.pack_into("<H", buf, 0x842, zero)
        struct.pack_into("<H", buf, 0x848, hist_idx)
        struct.pack_into("<H", buf, 0x84A, cnt)
        struct.pack_into("<I", buf, 0x874, acc_v)
        struct.pack_into("<I", buf, 0x878, acc_i)
        uc.mem_write(0x200005D0, bytes(buf))
        uc.mem_write(0x20000560 + 6, struct.pack("<H", iscale))
        uc.mem_write(0x20000560 + 8, bytes([bidir]))
        uc.mem_write(0x20000573, bytes([vscale]))
        uc.mem_write(0x20000EA4, struct.pack("<H", limit))
        uc.mem_write(0x20000EB4, struct.pack("<I", duty))
        uc.mem_write(0x200015D4, struct.pack("<I", 0x20007000))
        uc.mem_write(0x20007000 + 0x1C, struct.pack("<H", freq))
        uc.mem_write(0x20000E9E, b"\x00")
        uc.mem_write(0x4002045C, struct.pack("<H", rem))

    def telemetry(fn):
        call_thumb(uc, fn)
        return bytes(uc.mem_read(0x200005D0, 0x844))

    proc_cases = []
    for rem in (1000, 990, 980, 500, 20, 2, 0):
        for hi in (0, 1, 9):
            proc_cases.append(dict(rem=rem, hist_idx=hi))
    proc_cases += [dict(rem=990, hist_idx=0, pattern=p) for p in range(1, 5)]
    proc_cases += [dict(rem=980, hist_idx=9, freq=f) for f in (10, 20, 50, 373)]
    proc_cases += [dict(rem=500, hist_idx=0, bidir=1, zero=1900, iscale=3000)]
    proc_cases += [dict(rem=500, hist_idx=9, bidir=1, zero=1900, iscale=3000)]
    for c in proc_cases:
        setup(**c)
        stock = telemetry(0x08031B1E)
        setup(**c)
        c_fw = telemetry(syms["ADC_ProcessDmaWindow"])
        assert stock == c_fw, f"ADC_ProcessDmaWindow MISMATCH {c}"

    avg_cases = []
    for rem in (1000, 990, 500, 20, 2, 0):
        for cnt in (0, 8, 9, 10):
            avg_cases.append(dict(rem=rem, cnt=cnt, acc_v=123456, acc_i=654321))
    avg_cases += [dict(rem=500, cnt=3, pattern=2), dict(rem=500, cnt=9, bidir=1, zero=1900)]
    for c in avg_cases:
        setup(**c)
        stock = telemetry(0x08031D90)
        setup(**c)
        c_fw = telemetry(syms["ADC_CalcAvgCurrent"])
        assert stock == c_fw, f"ADC_CalcAvgCurrent MISMATCH {c}"

    for raw in (0, 1, 100, 1023, 1024, 2047, 2048, 2049, 3000, 4095):
        for bidir in (0, 1):
            setup(bidir=bidir, zero=2048, iscale=1500)
            s = call_thumb(uc, 0x08031938, r0=raw) & 0xFFFF
            setup(bidir=bidir, zero=2048, iscale=1500)
            c = call_thumb(uc, syms["ADC_ConvertCurrentMa"], r0=raw) & 0xFFFF
            assert s == c, f"ADC_ConvertCurrentMa MISMATCH raw={raw} bidir={bidir}: {s} vs {c}"

    for vals in ([], [0], [1, 2], [10, 21, 32, 43, 54, 65, 76, 87, 98, 0],
                 [0xFFFF] * 9 + [1], list(range(100, 120))):
        uc.mem_write(0x2000E800, struct.pack("<%dH" % len(vals), *vals) if vals else b"")
        s = call_thumb(uc, 0x08032740, r0=0x2000E800, r1=len(vals))
        c = call_thumb(uc, syms["Filter_U16"], r0=0x2000E800, r1=len(vals))
        assert s == c, f"Filter_U16 MISMATCH vals={vals}: {s} vs {c}"
    print(f"  PASS: ADC telemetry matched {len(proc_cases)} window, {len(avg_cases)} average, "
          f"20 current and 6 filter cases!")

def test_tool_state_machine():
    """Compare every tick, including helper ordering, against the stock routine.

    Both implementations use the same stock dependencies. Sensor/side-effect
    hooks isolate the state machine; the full-system suite runs real C helpers.
    """
    import itertools
    import random

    print("Testing Tool_StateMachine (multi-tick, faults, wake modes and boundaries)...")
    uc = init_uc_with_stock()
    sram_snap = bytes(uc.mem_read(SRAM_BASE, SRAM_SIZE))
    deps = [
        ("void", "Tool_SetState", "unsigned char s", "s", 0x0802AD58),
        ("unsigned char", "Tool_GetState", "void", "", 0x0802AD76),
        ("unsigned char", "Input_ConsumePressFlag", "unsigned char c", "c", 0x0802CA56),
        ("void", "Tool_StandResetWindow", "void", "", 0x0802F992),
        ("unsigned char", "Tool_IsInStand", "void", "", 0x0802F9CC),
        ("unsigned char", "Tool_IsWakeTriggered", "void", "", 0x0802FA1C),
        ("void", "Tip_ThermalGuardCheck", "void", "", 0x0802F03C),
        ("void", "Tip_PowerLimitRamp", "void", "", 0x0802F112),
        ("void", "Buzzer_Beep", "unsigned char ms", "ms", 0x080309F0),
        ("void", "ADC_ResetTcFilter", "void", "", 0x0802E8A4),
        ("void", "Flash_MarkDirty", "void", "", 0x08032690),
        ("float", "Graph_GetTempSample", "short age", "age", 0x0802B1A2),
        ("void", "GPIO_WriteBit", "unsigned b, unsigned short p, unsigned char v", "b,p,v", 0x0802F894),
    ]
    wrappers = "\n".join(
        f"{ret} {name}({args}) {{ return (({ret} (*)({args}))0x{addr | 1:x})({vals}); }}"
        for ret, name, args, vals, addr in deps
    ) + """
void RCC_APB2PeriphClockCmd(unsigned p, unsigned char en) {}
void GPIO_Init(unsigned b, const void *cfg) {}
void GPIO_SetBits(unsigned b, unsigned short p) {}
void GPIO_ResetBits(unsigned b, unsigned short p) {}
"""
    c_bin, syms = compile_c_for_uc(["src/tool_state.c"], wrappers)
    uc.mem_write(C_CODE_BASE, c_bin)
    env = {}
    events = []
    intercepted = {addr: name for _, name, _, _, addr in deps
                   if name not in ("Tool_SetState", "Tool_GetState", "Input_ConsumePressFlag", "Tool_StandResetWindow")}

    def dependency_hook(uc, addr, size, data):
        name = intercepted[addr]
        r0 = uc.reg_read(UC_ARM_REG_R0)
        if name == "GPIO_WriteBit":
            events.append((name, r0, uc.reg_read(UC_ARM_REG_R1), uc.reg_read(UC_ARM_REG_R2)))
        elif name == "Buzzer_Beep":
            events.append((name, r0))
        elif name == "Graph_GetTempSample":
            events.append((name, r0))
            val = env["old_temp"] if r0 == 3 else env["now_temp"]
            uc.reg_write(UC_ARM_REG_R0, struct.unpack("<I", struct.pack("<f", val))[0])
        elif name in ("Tool_IsInStand", "Tool_IsWakeTriggered"):
            events.append((name,))
            uc.reg_write(UC_ARM_REG_R0, env[{"Tool_IsInStand": "stand", "Tool_IsWakeTriggered": "wake"}[name]])
        else:
            events.append((name,))
            if name == "Tip_ThermalGuardCheck" and env.get("guard_fault"):
                uc.mem_write(0x20000E9E, b"\x10")
        uc.reg_write(UC_ARM_REG_PC, uc.reg_read(UC_ARM_REG_LR))

    for addr in intercepted:
        uc.hook_add(UC_HOOK_CODE, dependency_hook, begin=addr, end=addr)

    regions = [(0x200015C0, 0x28), (G_MASTER_ADDR, 0x80),
               (0x20003AAC, 0x10), (0x20001E0C, 0x14), (0x20007000, 0x38)]

    def run_case(label, ticks=1, **cfg):
        env.clear()
        env.update(stand=1, wake=0, tilt=0, now_temp=350.0, old_temp=350.0)
        env.update(cfg)
        uc.mem_write(SRAM_BASE, sram_snap)
        sm = bytearray(0x28)
        sm[0] = cfg.get("model", 1)
        sm[1] = cfg.get("lock", 0)
        struct.pack_into("<H", sm, 6, cfg.get("idle", 7))
        struct.pack_into("<HHH", sm, 0xE, cfg.get("prev", 350), cfg.get("poll", 0), cfg.get("guard", 0))
        struct.pack_into("<I", sm, 0x14, 0x20007000)
        struct.pack_into("<III", sm, 0x1C, cfg.get("sleep_timer", 0), cfg.get("standby_timer", 0), cfg.get("wake_timer", 0))
        uc.mem_write(0x200015C0, bytes(sm))
        preset = bytearray(0x38)
        struct.pack_into("<H", preset, 0, cfg.get("set_temp", 350))
        struct.pack_into("<H", preset, 4, cfg.get("sleep_limit", 1))
        preset[6] = cfg.get("standby_limit", 1)
        struct.pack_into("<H", preset, 0x1C, cfg.get("freq", 50))
        preset[0x32] = cfg.get("mode", 0) << 4
        preset[0x33] = 20
        uc.mem_write(0x20007000, bytes(preset))
        uc.mem_write(0x20000E9E, bytes([cfg.get("err", 0), cfg.get("state", 0)]))
        uc.mem_write(0x20000EA6, struct.pack("<H", cfg.get("override", 0)))
        uc.mem_write(0x20000EC4, struct.pack("<f", cfg.get("temp", 350.0)))
        uc.mem_write(0x20000E0E, struct.pack("<H", cfg.get("power", 0)))
        uc.mem_write(0x20000440, bytes([cfg.get("flags", 0)]))
        initial = bytes(uc.mem_read(SRAM_BASE, SRAM_SIZE))
        traces = []
        for fn in (0x0802F1FE, syms["Tool_StateMachine"]):
            uc.mem_write(SRAM_BASE, initial)
            trace = []
            for tick in range(ticks):
                # A later input event exercises consumption after multiple timer boundaries.
                key = cfg.get("key", 0) if tick in (0, 1002) else 0
                uc.mem_write(0x20003AAE, bytes([key]))
                events.clear()
                call_thumb(uc, fn)
                assert uc.reg_read(UC_ARM_REG_PC) == (SENTINEL_LR & ~1), f"{label}: routine did not return"
                trace.append((tuple(bytes(uc.mem_read(a, n)) for a, n in regions), tuple(events)))
            traces.append(trace)
        for tick, (stock, c) in enumerate(zip(*traces)):
            assert stock == c, f"{label}, tick {tick}: stock={stock!r}, C={c!r}"

    n = 0
    for state, mode, err in itertools.product(range(4), range(3), (0, 1)):
        run_case(f"sequence state={state} mode={mode} err={err}", ticks=1105,
                 state=state, mode=mode, err=err, lock=1, temp=349.0,
                 standby_timer=59)
        n += 1
    # Randomized one-call boundary coverage, deterministic for reproduction.
    rng = random.Random(128)
    for i in range(240):
        run_case(f"boundary {i}", state=rng.randrange(4), mode=rng.randrange(4),
                 lock=rng.randrange(3), key=rng.randrange(3), stand=rng.randrange(2),
                 wake=rng.randrange(2), model=rng.randrange(6), flags=rng.choice((0, 0x20)),
                 poll=rng.choice((0, 998, 1000, 65534)), guard=rng.choice((498, 499, 65534)),
                 freq=rng.choice((0, 11, 12, 18, 47, 48, 50, 96, 373, 1536, 65535)),
                 prev=rng.choice((345, 350)), temp=rng.choice((349.0, 350.0, 351.0)),
                 power=rng.choice((19, 20, 21)), old_temp=rng.choice((357.0, 358.0, 359.0, 380.0, 381.0)),
                 sleep_limit=rng.choice((0, 1)), sleep_timer=rng.choice((0, 1, 2)),
                 standby_limit=rng.choice((0, 1)), standby_timer=rng.choice((59, 60, 61)),
                 idle=rng.choice((999, 1000)), wake_timer=rng.choice((9, 10)),
                 override=rng.choice((0, 0, 1)), err=rng.choice((0, 0, 0, 1)),
                 guard_fault=rng.choice((False, False, True)))
        n += 1
    for temp in (float("nan"), float("inf"), float("-inf"), -0.0):
        run_case(f"temperature {temp}", lock=2, prev=345, temp=temp)
        n += 1
    print(f"  PASS: {n} state-machine scenarios, including 24 sequences of 1,105 calls!")


def test_thermocouple_and_pid_step():
    print("Testing Thermocouple_And_PID_Step (0x0802ADBE vs src/thermocouple.c)...")
    uc = init_uc_with_stock()
    sram_snap = bytes(uc.mem_read(SRAM_BASE, SRAM_SIZE))

    c_bin, syms = compile_c_for_uc(["src/thermocouple.c", "src/pid.c", "reconstruction/preset128.c", "reconstruction/temperature128.c", "reconstruction/tip_gate128.c", "reconstruction/control128.c"], """
void TIM0_Init(void) {}
void TIM0_SetFreq(unsigned short f) {}
void TIM1_SetDuty(unsigned short d) {}
void ADC_SampleAndFilterSensors(void) {}
void Sort_U16(volatile unsigned short *a, unsigned short l) {}
void PB15_AuxOn(void) {}
void PB15_AuxOff(void) {}
void Tool_DetectInit(void) {}
void GPIO_ResetBits(unsigned int b, unsigned short p) { (void)b; (void)p; }
unsigned char Tool_IsInStand(void) { return 0; }
unsigned char Tool_IsWakeTriggered(void) { return 0; }
void *tc22_memcpy_stub(void *d, const void *s, unsigned n) { return d; }
unsigned short Thermocouple_ReadFiltered(void) { return 0; }
void Heater_SetPWM(unsigned short duty) {}
""")
    uc.mem_write(C_CODE_BASE, c_bin)
    c_fn = syms["Thermocouple_And_PID_Step"]

    # Patch hardware/ADC polling stubs in stock Flash to 'bx lr' during isolated step test
    orig_samp = bytes(uc.mem_read(0x08030152, 2))
    uc.mem_write(0x08030152, b"\x70\x47")

    cases = [
        (500, 0x00, 0, 1),   # Normal heating
        (3800, 0x00, 0, 1),  # High raw ADC -> overtemp/open check
        (500, 0x01, 2, 0),   # No tool / Standby
    ]
    mismatches = 0
    for tc_raw, err_flags, state, tip_model in cases:
        for is_c in (False, True):
            uc.mem_write(SRAM_BASE, sram_snap)
            uc.mem_write(0x2000375E, struct.pack("<HH", tc_raw, tc_raw))
            uc.mem_write(G_MASTER_ADDR + 0x52, bytes([err_flags, state]))
            uc.mem_write(0x200015C0, bytes([tip_model]))
            call_thumb(uc, c_fn if is_c else 0x0802ADBE)
            master = uc.mem_read(G_MASTER_ADDR, G_MASTER_SIZE)
            duty = struct.unpack_from("<I", master, 0x68)[0]
            temp = struct.unpack_from("<f", master, 0x70)[0]
            if not is_c:
                s_duty, s_temp = duty, temp
            else:
                c_duty, c_temp = duty, temp
        if s_duty != c_duty or abs(s_temp - c_temp) > 0.5:
            print(f"  MISMATCH (raw={tc_raw}, err=0x{err_flags:02x}, st={state}): "
                  f"stock=(duty={s_duty}, T={s_temp:.2f}) vs c=(duty={c_duty}, T={c_temp:.2f})")
            mismatches += 1
    uc.mem_write(0x08030152, orig_samp)
    assert mismatches == 0, f"Thermocouple_And_PID_Step had {mismatches} mismatches"
    print(f"  PASS: Thermocouple_And_PID_Step matched all {len(cases)} cases!")


def test_heater_pwm():
    print("Testing Heater_SetPWM (0x0802E660 vs src/heater_pwm.c)...")
    uc = init_uc_with_stock()
    sram_snap = bytes(uc.mem_read(SRAM_BASE, SRAM_SIZE))

    c_bin, syms = compile_c_for_uc(["src/heater_pwm.c", "src/hal_drivers.c", "reconstruction/clock128.c"],
                                   "void Buzzer_Beep(unsigned char ms) { (void)ms; }\n"
                                   "void ADC_SampleSwitch(void) {}\n"
                                   "void ADC_CalcAvgCurrent(void) {}\n"
                                   "void Graph_SampleAndFilter(void) {}\n"
                                   "void PB15_AuxOff(void) {}\n"
                                   "void ADC_ProcessDmaWindow(void) {}")
    uc.mem_write(C_CODE_BASE, c_bin)
    c_fn = syms["Heater_SetPWM"]

    # (duty_permille, power_limit_pct, freq_hz, tim0_arr)
    cases = [
        (0,    100, 50,  1999),
        (500,  100, 50,  1999),
        (1000, 100, 50,  1999),
        (800,  75,  50,  1999),
        (960,  100, 200, 499),
        (1200, 100, 50,  1999), # >1000 clamps to 0
    ]
    mismatches = 0
    for duty, limit_pct, freq, arr in cases:
        for is_c in (False, True):
            uc.mem_write(SRAM_BASE, sram_snap)
            uc.mem_write(0x40012C00, b"\x00" * 0x50)
            uc.mem_write(0x20003AD0, struct.pack("<H", arr))
            uc.mem_write(0x20000EA4, struct.pack("<H", limit_pct))
            uc.mem_write(0x20001A74, struct.pack("<H", freq))
            call_thumb(uc, c_fn if is_c else 0x0802E660, r0=duty)
            ccr3, ccr4 = struct.unpack("<HH", uc.mem_read(0x40012C3C, 4))
            # Wait: 0x3C is 32-bit word CCR3, 0x40 is 32-bit word CCR4!
            ccr3 = struct.unpack("<H", uc.mem_read(0x40012C3C, 2))[0]
            ccr4 = struct.unpack("<H", uc.mem_read(0x40012C40, 2))[0]
            if not is_c:
                s_ccr3, s_ccr4 = ccr3, ccr4
            else:
                c_ccr3, c_ccr4 = ccr3, ccr4
        if s_ccr3 != c_ccr3 or s_ccr4 != c_ccr4:
            print(f"  MISMATCH (duty={duty}, lim={limit_pct}, f={freq}): "
                  f"stock=(CCR3={s_ccr3}, CCR4={s_ccr4}) vs c=(CCR3={c_ccr3}, CCR4={c_ccr4})")
            mismatches += 1
    assert mismatches == 0, f"Heater_SetPWM had {mismatches} mismatches"
    print(f"  PASS: Heater_SetPWM matched all {len(cases)} cases!")


def test_adc_sample_and_filter():
    print("Testing ADC_SampleAndFilterSensors (0x08030152 vs src/adc_cal.c)...")
    uc = init_uc_with_stock()
    sram_snap = bytes(uc.mem_read(SRAM_BASE, SRAM_SIZE))

    c_bin, syms = compile_c_for_uc(["src/adc_cal.c"],
                                   "void RCC_APB2PeriphClockCmd(unsigned int p, unsigned char en){}\n"
                                   "void RCC_AHBPeriphClockCmd(unsigned int p, unsigned char en){}\n"
                                   "void RCC_ADCCLKConfig(unsigned int d){}\n"
                                   "void GPIO_Init(unsigned int b, const void *c){}\n"
                                   "void GPIO_SetBits(unsigned int b, unsigned short p){}\n"
                                   "void GPIO_WriteBit(unsigned int b, unsigned short p, unsigned char v){}\n"
                                   "unsigned char GPIO_ReadInputDataBit(unsigned int b, unsigned short p){return 0;}\n"
                                   "void DMA_DeInit(unsigned int c){}\n"
                                   "void DMA_Init(unsigned int c, const void *d){}\n"
                                   "void DMA_Cmd(unsigned int c, unsigned char e){}\n"
                                   "void ADC_Init(unsigned int a, const void *c){}\n"
                                   "void ADC_TempSensorVrefintCmd(unsigned char e){}\n"
                                   "void ADC_RegularChannelConfig(unsigned int a, unsigned char c, unsigned char r, unsigned char s){}\n"
                                   "void ADC_DMACmd(unsigned int a, unsigned char e){}\n"
                                   "void ADC_ExternalTrigConvCmd(unsigned int a, unsigned char e){}\n"
                                   "void ADC_Cmd(unsigned int a, unsigned char e){}\n"
                                   "void ADC_ResetCalibration(unsigned int a){}\n"
                                   "unsigned char ADC_GetResetCalibrationStatus(unsigned int a){return 0;}\n"
                                   "void ADC_StartCalibration(unsigned int a){}\n"
                                   "unsigned char ADC_GetCalibrationStatus(unsigned int a){return 0;}\n"
                                   "void ADC_SoftwareStartConvCmd(unsigned int a, unsigned char e){}\n")
    uc.mem_write(C_CODE_BASE, c_bin)
    c_fn = syms["ADC_SampleAndFilterSensors"]

    # The stock filter rings live at fixed offsets from 0x2000363C
    # (0x2000372C..0x2000375C), so compare the whole buffer/ring area and every
    # derived global across repeated calls, not just the two NTC temperatures.
    def snap_state():
        return (bytes(uc.mem_read(0x2000363C, 0x124)),
                bytes(uc.mem_read(0x200005C8, 2)),
                bytes(uc.mem_read(0x20001E1A, 2)),
                bytes(uc.mem_read(0x20003AF8, 2)),
                bytes(uc.mem_read(0x20003AFA, 2)),
                bytes(uc.mem_read(0x20001E18, 2)))

    cases = []
    for amb_raw, mos_raw in ((2000, 1800), (3100, 2500), (1200, 900),
                             (4095, 0), (0, 4095), (2000, 2000)):
        for vbus_en in (0, 1):
            cases.append((amb_raw, mos_raw, vbus_en))
    mismatches = 0
    for amb_raw, mos_raw, vbus_en in cases:
        runs = []
        for is_c in (False, True):
            uc.mem_write(SRAM_BASE, sram_snap)
            uc.mem_write(0x20000572, bytes([vbus_en]))
            trace = []
            for tick in range(6):
                vals = []
                for i in range(30):
                    vals.append(((amb_raw + tick * 13 + i) & 0xFFF,
                                 (mos_raw + tick * 7 + i * 3) & 0xFFF))
                uc.mem_write(0x2000363C, struct.pack("<60H", *[v for pair in vals for v in pair]))
                call_thumb(uc, c_fn if is_c else 0x08030152)
                trace.append(snap_state())
            runs.append(trace)
        if runs[0] != runs[1]:
            for tick, (s_run, c_run) in enumerate(zip(*runs)):
                if s_run != c_run:
                    print(f"  MISMATCH (amb={amb_raw}, mos={mos_raw}, vbus_en={vbus_en}) tick {tick}")
                    for k, name in ((1, "amb"), (2, "mos"), (3, "vbus"), (4, "tc"), (5, "vref")):
                        print(f"    {name}: stock={s_run[k].hex()} c={c_run[k].hex()}")
                    bd = [i for i in range(0, len(s_run[0]), 2) if s_run[0][i:i+2] != c_run[0][i:i+2]]
                    print(f"    buffer diffs: {[(hex(0x2000363c+i), s_run[0][i:i+2].hex(), c_run[0][i:i+2].hex()) for i in bd[:8]]}")
                    print(f"    ch5 ring={struct.unpack('<6H', s_run[0][0x114:0x120])}")
                    break
            mismatches += 1
    assert mismatches == 0, f"ADC_SampleAndFilterSensors had {mismatches} mismatches"
    print(f"  PASS: ADC_SampleAndFilterSensors matched {len(cases)} multi-call cases "
          f"including fixed ring addresses and temperature clamps!")




def test_adc_init_sequences():
    print("Testing ADC GPIO/DMA/ADC2/Calibrate initialization sequences...")
    # Compile the reconstructed init code with wrappers that execute the stock
    # SPL helpers. The comparison isolates the C code's call order and arguments
    # from the helper bodies (which are audited separately).
    stubs = """
void GPIO_Init(unsigned b, const void *c) { ((void (*)(unsigned, const void *))0x0802f7b5)(b, c); }
unsigned char GPIO_ReadInputDataBit(unsigned b, unsigned short p) { return ((unsigned char (*)(unsigned, unsigned short))0x0802f871)(b, p); }
void GPIO_WriteBit(unsigned b, unsigned short p, unsigned char v) { ((void (*)(unsigned, unsigned short, unsigned char))0x0802f895)(b, p, v); }
void GPIO_SetBits(unsigned b, unsigned short p) { ((void (*)(unsigned, unsigned short))0x0802f88d)(b, p); }
void GPIO_ResetBits(unsigned b, unsigned short p) { ((void (*)(unsigned, unsigned short))0x0802f891)(b, p); }
void RCC_APB2PeriphClockCmd(unsigned p, unsigned char e) { ((void (*)(unsigned, unsigned char))0x0803060d)(p, e); }
void RCC_AHBPeriphClockCmd(unsigned p, unsigned char e) { ((void (*)(unsigned, unsigned char))0x080305f9)(p, e); }
void RCC_ADCCLKConfig(unsigned d) { ((void (*)(unsigned))0x08030551)(d); }
void DMA_DeInit(unsigned c) { ((void (*)(unsigned))0x0803293d)(c); }
void DMA_Init(unsigned c, const void *d) { ((void (*)(unsigned, const void *))0x08032a2d)(c, d); }
void DMA_Cmd(unsigned c, unsigned char e) { ((void (*)(unsigned, unsigned char))0x08032a77)(c, e); }
void ADC_Init(unsigned a, const void *c) { ((void (*)(unsigned, const void *))0x08032785)(a, c); }
void ADC_TempSensorVrefintCmd(unsigned char e) { ((void (*)(unsigned char))0x080328e9)(e); }
void ADC_RegularChannelConfig(unsigned a, unsigned char c, unsigned char r, unsigned char st) { ((void (*)(unsigned, unsigned char, unsigned char, unsigned char))0x08032835)(a, c, r, st); }
void ADC_DMACmd(unsigned a, unsigned char e) { ((void (*)(unsigned, unsigned char))0x080327d7)(a, e); }
void ADC_ExternalTrigConvCmd(unsigned a, unsigned char e) { ((void (*)(unsigned, unsigned char))0x080328b9)(a, e); }
void ADC_Cmd(unsigned a, unsigned char e) { ((void (*)(unsigned, unsigned char))0x080327c5)(a, e); }
void ADC_ResetCalibration(unsigned a) { ((void (*)(unsigned))0x080327fb)(a); }
unsigned char ADC_GetResetCalibrationStatus(unsigned a) { return ((unsigned char (*)(unsigned))0x08032805)(a); }
void ADC_StartCalibration(unsigned a) { ((void (*)(unsigned))0x0803280f)(a); }
unsigned char ADC_GetCalibrationStatus(unsigned a) { return ((unsigned char (*)(unsigned))0x08032819)(a); }
void ADC_SoftwareStartConvCmd(unsigned a, unsigned char e) { ((void (*)(unsigned, unsigned char))0x08032823)(a, e); }
"""
    c_bin, syms = compile_c_for_uc(["src/adc_cal.c"], stubs)
    snap_uc = init_uc_with_stock(mclass=True)
    sram_snap = bytes(snap_uc.mem_read(SRAM_BASE, SRAM_SIZE))

    def run(addr):
        uc = init_uc_with_stock(mclass=True)
        uc.mem_write(C_CODE_BASE, c_bin)
        # Make the calibration-status polls terminate; the register writes under
        # test are unchanged by this patch.
        uc.mem_write(0x08032804, bytes.fromhex("00207047"))
        uc.mem_write(0x08032818, bytes.fromhex("00207047"))
        uc.mem_write(SRAM_BASE, sram_snap)
        writes = []
        uc.hook_add(UC_HOOK_MEM_WRITE,
                    lambda u, a, ad, sz, v, d: writes.append((ad, sz, v))
                    if 0x40000000 <= ad < 0x40030000 else None,
                    begin=0x40000000, end=0x40030000)
        call_thumb(uc, addr)
        return writes

    for name, stock_addr, c_name in (
            ("ADC_GpioInit", 0x08030128, "ADC_GpioInit"),
            ("ADC_DmaInit", 0x080300D0, "ADC_DmaInit"),
            ("ADC2_Init", 0x0803650C, "ADC2_Init"),
            ("ADC_CalibrateAndInit", 0x0803001C, "ADC_CalibrateAndInit")):
        stock = run(stock_addr)
        c_fw = run(syms[c_name])
        assert stock == c_fw, (
            f"{name} MMIO sequence mismatch: stock={len(stock)} C={len(c_fw)}; "
            f"first diff={next(((i, stock[i], c_fw[i]) for i in range(min(len(stock), len(c_fw)))
                                if stock[i] != c_fw[i]), None)}"
        )
    print("  PASS: ADC init MMIO sequences match stock (GPIO 2, DMA 12, ADC2 21, Calibrate 30 writes)!")


def test_hal_adc_dma_gpio_helpers():
    print("Testing HAL ADC/DMA/GPIO helper bodies...")
    stubs = """
void Buzzer_Beep(unsigned char ms) { (void)ms; }
void ADC_SampleSwitch(void) {}
void ADC_CalcAvgCurrent(void) {}
void Graph_SampleAndFilter(void) {}
void PB15_AuxOff(void) {}
void ADC_ProcessDmaWindow(void) {}
"""
    c_bin, syms = compile_c_for_uc(["src/hal_drivers.c", "reconstruction/clock128.c"], stubs)
    uc = init_uc_with_stock(mclass=True)
    sram_snap = bytes(uc.mem_read(SRAM_BASE, SRAM_SIZE))
    uc.mem_write(C_CODE_BASE, c_bin)

    def run(fn, r0, r1, r2, r3, start, n):
        uc.mem_write(SRAM_BASE, sram_snap)
        uc.mem_write(0x40012400, bytes(0x100))
        uc.mem_write(0x40012800, bytes(0x100))
        uc.mem_write(0x40020000, bytes(0x100))
        uc.mem_write(0x40010C00, bytes(0x20))
        uc.mem_write(0x40021000, bytes(0x20))
        call_thumb(uc, fn, r0=r0, r1=r1, r2=r2, r3=r3)
        return bytes(uc.mem_read(start, n))

    def compare(name, stock_addr, c_name, r0=0, r1=0, r2=0, r3=0,
                start=0x40012400, n=0x60):
        s = run(stock_addr, r0, r1, r2, r3, start, n)
        c = run(syms[c_name], r0, r1, r2, r3, start, n)
        assert s == c, f"{name} MISMATCH: " + str(
            [(hex(start + i), s[i], c[i]) for i in range(n) if s[i] != c[i]][:8])

    for mode, scan, cont, ext, align, nbr in (
            (0x60000, 1, 1, 0xE0000, 0, 2),
            (0, 0, 0, 0, 0, 1),
            (0x10000, 1, 0, 0x40000, 0x100, 4),
            (0x70000, 1, 1, 0x80000, 0, 4)):
        cfg = struct.pack("<IBBHIIB3x", mode, scan, cont, 0, ext, align, nbr)
        uc.mem_write(0x2000E000, cfg)
        compare(f"ADC_Init({mode:#x},{nbr})", 0x08032784, "ADC_Init",
                0x40012400, 0x2000E000, start=0x40012400, n=0x60)

    for en in (0, 1):
        compare(f"ADC_Cmd({en})", 0x080327C4, "ADC_Cmd", 0x40012400, en, start=0x40012400, n=0x10)
        compare(f"ADC_DMACmd({en})", 0x080327D6, "ADC_DMACmd", 0x40012400, en, start=0x40012400, n=0x10)
        compare(f"ADC_ExternalTrigConvCmd({en})", 0x080328B8, "ADC_ExternalTrigConvCmd",
                0x40012400, en, start=0x40012400, n=0x10)
        compare(f"ADC_TempSensorVrefintCmd({en})", 0x080328E8, "ADC_TempSensorVrefintCmd",
                en, 0, start=0x40012400, n=0x10)
        compare(f"ADC_SoftwareStartConvCmd({en})", 0x08032822, "ADC_SoftwareStartConvCmd",
                0x40012400, en, start=0x40012400, n=0x10)
    compare("ADC_ResetCalibration", 0x080327FA, "ADC_ResetCalibration", 0x40012400,
            start=0x40012400, n=0x10)
    for ch, rank, sample in ((2, 1, 3), (3, 2, 6), (1, 1, 3), (0, 2, 6)):
        compare(f"ADC_RegularChannelConfig({ch},{rank},{sample})", 0x08032834,
                "ADC_RegularChannelConfig", 0x40012400, ch, rank, sample,
                start=0x40012400, n=0x60)

    for p, m, inc, msz, psz, mode, pri, m2m, direction in (
            (0x40013C4C, 0x200005D0, 0x80, 0x400, 0x100, 0x20, 0x2000, 0, 0),
            (0x4001244C, 0x2000363C, 0x80, 0x800, 0x200, 0x20, 0x2000, 0, 0),
            (0, 0, 0, 0, 0, 0, 0, 1, 0)):
        cfg = struct.pack("<IIIIIIIIIII", p, m, direction, 1000, 0, inc, psz, msz, mode, pri, m2m)
        uc.mem_write(0x2000E000, cfg)
        compare("DMA_Init", 0x08032A2C, "DMA_Init", 0x40020008, 0x2000E000,
                start=0x40020008, n=0x10)
    for en in (0, 1):
        compare(f"DMA_Cmd({en})", 0x08032A76, "DMA_Cmd", 0x40020008, en,
                start=0x40020008, n=8)
    compare("DMA_DeInit", 0x0803293C, "DMA_DeInit", 0x40020008,
            start=0x40020000, n=0x20)
    for cnt in (0, 0x3C, 0xFFFF):
        compare(f"DMA_SetCurrDataCounter({cnt})", 0x08032A8E,
                "DMA_SetCurrDataCounter", 0x40020008, cnt, start=0x40020008, n=8)

    for pin, speed, mode in ((0x14, 3, 0), (0x1, 3, 0x10), (0x100, 3, 0x10),
                             (0x8000, 3, 0x10), (0xFFFF, 2, 0x8)):
        cfg = struct.pack("<HBB", pin, speed, mode)
        uc.mem_write(0x2000E000, cfg)
        compare(f"GPIO_Init({pin:#x},{mode:#x})", 0x0802F7B4, "GPIO_Init",
                0x40010C00, 0x2000E000, start=0x40010C00, n=0x10)

    for en in (0, 1):
        compare(f"TIM_Cmd({en})", 0x08031832, "TIM_Cmd", 0x40012C00, en,
                start=0x40012C00, n=0x10)
        compare(f"TIM_CtrlPWMOutputs({en})", 0x0803184A, "TIM_CtrlPWMOutputs",
                0x40012C00, en, start=0x40012C00, n=0x10)
    for it in (1, 8, 16, 0x1FF):
        for en in (0, 1):
            compare(f"TIM_ITConfig({it:#x},{en})", 0x08031860, "TIM_ITConfig",
                    0x40012C00, it, en, start=0x40012C00, n=0x10)
    for arr in (0, 1, 999, 0xFFFF):
        compare(f"TIM_SetARR({arr})", 0x080318C8, "TIM_SetARR", 0x40012C00,
                arr, start=0x40012C00, n=0x10)
        compare(f"TIM_SetCCR3({arr})", 0x080318CC, "TIM_SetCCR3", 0x40012C00,
                arr, start=0x40012C00, n=0x10)
        compare(f"TIM_SetCCR4({arr})", 0x080318D0, "TIM_SetCCR4", 0x40012C00,
                arr, start=0x40012C00, n=0x10)
    for presc, cnt, per, clk, rep in ((0, 0, 999, 0, 0), (1, 2, 499, 0x100, 3),
                                      (0xFFFF, 0xFFFF, 0xFFFF, 0x300, 0xFF)):
        tb = struct.pack("<HHHHB3x", presc, cnt, per, clk, rep)
        uc.mem_write(0x2000E000, tb)
        compare(f"TIM_TimeBaseInit({presc},{per},{clk})", 0x08031658,
                "TIM_TimeBaseInit", 0x40012C00, 0x2000E000, start=0x40012C00, n=0x50)
    oc = struct.pack("<8H", 0x60, 0x55, 0xAA, 123, 0x2, 0x4, 0x8, 0x10)
    for addr, c_name in ((0x080316E6, "TIM_OC1Init"),
                         (0x08031766, "TIM_OC3Init"),
                         (0x080317D8, "TIM_OC4Init")):
        uc.mem_write(0x2000E000, oc)
        compare(c_name, addr, c_name, 0x40012C00, 0x2000E000,
                start=0x40012C00, n=0x50)

    # Regression: DMA2 Ch5 valid vs out-of-range Ch6 (upper bound 0x40020458)
    for ch_name, ch_addr in (("DMA2_Ch5", 0x40020458), ("DMA2_Ch6_oob", 0x4002046C)):
        res = []
        for fn in (0x0803293C, syms["DMA_DeInit"]):
            uc.mem_write(SRAM_BASE, sram_snap)
            uc.mem_write(0x40020400, bytes(0x80))
            if ch_addr == 0x40020458:
                uc.mem_write(ch_addr, b"\xAA" * 0x14)
            call_thumb(uc, fn, r0=ch_addr)
            res.append(bytes(uc.mem_read(0x40020400, 0x80)))
        assert res[0] == res[1], f"DMA_DeInit({ch_name}) MISMATCH"
        if ch_addr == 0x4002046C:
            assert res[1][4:8] == bytes(4), "DMA_DeInit wrote DMA2->IFCR for Ch6"

    # Regression: TIM_TimeBaseInit across advanced/general/basic/16b timers
    for tim_name, tim_base in (("TIM8", 0x40013400), ("TIM3", 0x40000400),
                               ("TIM7", 0x40001400), ("TIM15", 0x40014000)):
        for presc, cnt, per, clk, rep in ((0, 0x10, 999, 0x100, 3),
                                          (1, 0x20, 499, 0x200, 0xFF)):
            res = []
            for fn in (0x08031658, syms["TIM_TimeBaseInit"]):
                uc.mem_write(SRAM_BASE, sram_snap)
                uc.mem_write(tim_base, bytes(0x50))
                uc.mem_write(0x2000E000, struct.pack("<HHHHB3x", presc, cnt, per, clk, rep))
                call_thumb(uc, fn, r0=tim_base, r1=0x2000E000)
                res.append(bytes(uc.mem_read(tim_base, 0x50)))
            assert res[0] == res[1], (
                f"TIM_TimeBaseInit({tim_name},{presc},{cnt:#x},{clk:#x},{rep}) MISMATCH"
            )
    print("  PASS: ADC/DMA/GPIO/TIM helper bodies match stock (including DMA IFCR clearing)!")


def test_tim0_init_sequence():
    print("Testing TIM0_Init heater timer/gate initialization sequence...")
    stubs = """
void Buzzer_Beep(unsigned char ms) { (void)ms; }
void ADC_SampleSwitch(void) {}
void ADC_CalcAvgCurrent(void) {}
void Graph_SampleAndFilter(void) {}
void ADC_ProcessDmaWindow(void) {}
void PB15_AuxOff(void) {}
void PB15_AuxOn(void) {}
"""
    c_bin, syms = compile_c_for_uc(
        ["src/heater_pwm.c", "src/hal_drivers.c", "reconstruction/clock128.c"], stubs)
    snap = bytes(init_uc_with_stock(mclass=True).mem_read(SRAM_BASE, SRAM_SIZE))

    def run(addr):
        uc = init_uc_with_stock(mclass=True)
        uc.mem_write(C_CODE_BASE, c_bin)
        uc.mem_write(SRAM_BASE, snap)
        writes = []
        uc.hook_add(UC_HOOK_MEM_WRITE,
                    lambda u, a, ad, sz, v, d: writes.append((ad, sz, v))
                    if (0x40000000 <= ad < 0x40030000 or 0xE000E100 <= ad < 0xE000E420)
                    else None,
                    begin=0x40000000, end=0xE000E420)
        call_thumb(uc, addr)
        return writes

    stock = run(0x0802E476)
    c_fw = run(syms["TIM0_Init"])
    assert stock == c_fw, (
        f"TIM0_Init MMIO sequence mismatch: stock={len(stock)} C={len(c_fw)}; "
        f"first diff={next(((i, stock[i], c_fw[i]) for i in range(min(len(stock), len(c_fw)))
                            if stock[i] != c_fw[i]), None)}"
    )
    assert len(stock) == 48, f"Unexpected stock TIM0_Init write count {len(stock)}"
    print(f"  PASS: TIM0_Init matched all {len(stock)} stock MMIO writes "
          f"(PB1 gate high, DBGMCU, TIM3/TIM0 reset and enable order)!")


def test_exti_usart_rcc_helpers():
    print("Testing EXTI encoder / USART / RCC flag helpers...")
    stubs = """
void Buzzer_Beep(unsigned char ms) { (void)ms; }
void ADC_SampleSwitch(void) {}
void ADC_CalcAvgCurrent(void) {}
void Graph_SampleAndFilter(void) {}
void PB15_AuxOff(void) {}
void ADC_ProcessDmaWindow(void) {}
"""
    c_bin, syms = compile_c_for_uc(["src/hal_drivers.c", "reconstruction/clock128.c"], stubs)
    snap = bytes(init_uc_with_stock(mclass=True).mem_read(SRAM_BASE, SRAM_SIZE))

    def fresh():
        uc = init_uc_with_stock(mclass=True)
        uc.mem_write(C_CODE_BASE, c_bin)
        uc.mem_write(SRAM_BASE, snap)
        return uc

    def usart_run(addr, cfg, r0=0x40013800, cr1_init=0):
        uc = fresh()
        uc.mem_write(0x40013800, bytes(0x20))
        uc.mem_write(0x4001380C, struct.pack("<H", cr1_init))
        uc.mem_write(0x2000E000, cfg)
        call_thumb(uc, addr, r0=r0, r1=0x2000E000)
        return bytes(uc.mem_read(0x40013800, 0x20))

    for cr1_init in (0x0000, 0x8000):
        for baud, word, stop, parity, mode, flow in (
                (115200, 0, 0, 0, 0x200C, 0),
                (9600, 0x1000, 0x2000, 0x400, 0x200C, 0x100),
                (0, 0, 0, 0, 0, 0),
                (921600, 0x1000, 0, 0x600, 0x200C, 0x300)):
            cfg = struct.pack("<IHHHHH2x", baud, word, stop, parity, mode, flow)
            assert usart_run(0x08036D30, cfg, cr1_init=cr1_init) == usart_run(syms["USART_Init"], cfg, cr1_init=cr1_init), \
                f"USART_Init MISMATCH baud={baud} cr1_init={cr1_init:#x}"

    for name, stock_addr, c_name, args in (
            ("USART_Cmd(1)", 0x08036DF0, "USART_Cmd", (0x40013800, 1)),
            ("USART_Cmd(0)", 0x08036DF0, "USART_Cmd", (0x40013800, 0)),
            ("USART_DMACmd(1)", 0x08036E08, "USART_DMACmd", (0x40013800, 0x40, 1)),
            ("USART_DMACmd(0)", 0x08036E08, "USART_DMACmd", (0x40013800, 0x40, 0)),
            ("USART_ClearFlag", 0x08036E18, "USART_ClearFlag", (0x40013800, 0x10))):
        for init_byte in (0x00, 0xFF):
            def go(fn):
                uc = fresh()
                uc.mem_write(0x40013800, bytes([init_byte]) * 0x20)
                call_thumb(uc, fn, r0=args[0], r1=args[1], r2=args[2] if len(args) > 2 else 0)
                return bytes(uc.mem_read(0x40013800, 0x20))
            assert go(stock_addr) == go(syms[c_name]), f"{name} MISMATCH init={init_byte:#x}"

    for usart_base in (0x40013800, 0x40004400, 0x40004800, 0x40004C00, 0x40005000, 0x40005400):
        def deinit(addr):
            uc = fresh()
            writes = []
            uc.hook_add(UC_HOOK_MEM_WRITE,
                        lambda u, a, ad, sz, v, d: writes.append((ad, sz, v))
                        if 0x40021000 <= ad < 0x40021040 else None,
                        begin=0x40021000, end=0x40021040)
            call_thumb(uc, addr, r0=usart_base)
            return writes
        assert deinit(0x08036CA0) == deinit(syms["USART_DeInit"]), f"USART_DeInit MISMATCH base={usart_base:#x}"

    def exti(addr):
        uc = fresh()
        log = []
        uc.hook_add(UC_HOOK_MEM_WRITE,
                    lambda u, a, ad, sz, v, d: log.append((ad, sz, v))
                    if 0x40000000 <= ad < 0xE000E500 else None,
                    begin=0x40000000, end=0xE000E500)
        call_thumb(uc, addr)
        return log
    assert exti(0x0803079E) == exti(syms["EXTI_ConfigEncoder"]), "EXTI_ConfigEncoder MISMATCH"

    def rcc_flag(addr, flag):
        uc = fresh()
        uc.mem_write(0x40021000, bytes.fromhex("03030003" + "0a000000" + "03000000" + "01000000"))
        uc.mem_write(0x40021020, bytes.fromhex("80000000"))
        uc.mem_write(0x40021024, bytes.fromhex("02000000"))
        return call_thumb(uc, addr, r0=flag) & 1
    for flag in range(0, 0x100):
        assert rcc_flag(0x0803065C, flag) == rcc_flag(syms["RCC_GetFlagStatus"], flag), \
            f"RCC_GetFlagStatus MISMATCH flag={flag:#x}"
    print("  PASS: EXTI encoder, USART init/command/clear/DeInit and all 256 RCC flag encodings match!")


def test_buzzer_helpers():
    print("Testing Buzzer_Beep / Buzzer_Tick...")
    c_bin, syms = compile_c_for_uc(
        ["src/buzzer.c", "src/hal_drivers.c", "reconstruction/clock128.c"], "")
    snap = bytes(init_uc_with_stock(mclass=True).mem_read(SRAM_BASE, SRAM_SIZE))

    def run(addr, volume, arr, timer=0, active=0, elapsed=0):
        uc = init_uc_with_stock(mclass=True)
        uc.mem_write(C_CODE_BASE, c_bin)
        uc.mem_write(SRAM_BASE, snap)
        uc.mem_write(0x40013400, bytes(0x50))
        uc.mem_write(0x20000430 + 0x0F, bytes([volume]))
        uc.mem_write(0x20003762, struct.pack("<H", timer))
        uc.mem_write(0x20003764, struct.pack("<H", arr))
        uc.mem_write(0x20003766, struct.pack("<H", active))
        call_thumb(uc, addr, r0=elapsed)
        return (bytes(uc.mem_read(0x40013400, 0x50)),
                bytes(uc.mem_read(0x20003762, 6)))

    for volume in (0, 5, 10, 15):
        for arr in (16, 32, 100):
            assert run(0x080309F0, volume, arr) == run(syms["Buzzer_Beep"], volume, arr), \
                f"Buzzer_Beep MISMATCH vol={volume} arr={arr}"
    for timer, active, elapsed in ((0, 0, 0), (0, 10, 0), (40, 0, 10),
                                   (40, 10, 10), (5, 10, 10), (100, 50, 100)):
        assert run(0x08030A30, 0, 32, timer, active, elapsed) == \
               run(syms["Buzzer_Tick"], 0, 32, timer, active, elapsed), \
               f"Buzzer_Tick MISMATCH timer={timer} active={active} elapsed={elapsed}"

    # Buzzer_Init MMIO init order & final register state parity (TimInit -> GpioInit)
    init_runs = []
    for fn in (0x080309E0, syms["Buzzer_Init"]):
        uc = init_uc_with_stock(mclass=True)
        uc.mem_write(C_CODE_BASE, c_bin)
        uc.mem_write(SRAM_BASE, snap)
        uc.mem_write(0x40021000, struct.pack("<III", 0x03030003, 0x001D040A, 0))
        uc.mem_write(0x4002100C, bytes(0x14))
        uc.mem_write(0x40010C00, bytes(0x20))
        uc.mem_write(0x40013400, bytes(0x50))
        writes = []
        def _buzz_hook(u, access, address, size, value, user_data):
            if 0x40000000 <= address < 0x40030000:
                writes.append((address, size, value & ((1 << (size * 8)) - 1)))
        h = uc.hook_add(UC_HOOK_MEM_WRITE, _buzz_hook)
        call_thumb(uc, fn)
        uc.hook_del(h)
        init_runs.append((
            writes,
            bytes(uc.mem_read(0x40021000, 0x20)),
            bytes(uc.mem_read(0x40010C00, 0x20)),
            bytes(uc.mem_read(0x40013400, 0x50)),
        ))
    assert init_runs[0] == init_runs[1], (
        f"Buzzer_Init MISMATCH:\n  stock_writes={init_runs[0][0]}\n  c_writes={init_runs[1][0]}"
    )
    print("  PASS: buzzer beep volume/ARR, tick timing, and Buzzer_Init match stock!")


def test_settings_reset_defaults():
    print("Testing Settings_ResetDefaults field/preserve behavior...")
    c_bin, syms = compile_c_for_uc(["src/flash_cfg.c"],
                                   "void Heater_EmergencyOff(unsigned char v) { (void)v; }\n")
    uc = init_uc_with_stock(mclass=True)
    snap = bytes(uc.mem_read(SRAM_BASE, SRAM_SIZE))
    uc.mem_write(C_CODE_BASE, c_bin)

    def run(addr, data):
        uc.mem_write(SRAM_BASE, snap)
        uc.mem_write(0x20000430, data)
        call_thumb(uc, addr)
        return bytes(uc.mem_read(0x20000430, 0x144))

    import random
    rng = random.Random(0xC22)
    patterns = [bytes(0x150), bytes([0xFF]) * 0x150, bytes([0xA5]) * 0x150]
    patterns += [bytes(rng.randrange(256) for _ in range(0x150)) for _ in range(20)]
    for index, data in enumerate(patterns):
        stock = run(0x080322B8, data)
        c_fw = run(syms["Settings_ResetDefaults"], data)
        # v1.31 intentional deltas: +0x10 theme Graph + scalding enabled, and
        # +0x13 migration marker. Everything else must stay byte-identical.
        unexpected = [(hex(0x20000430 + i), stock[i], c_fw[i])
                      for i in range(0x144) if i not in (0x10, 0x13) and stock[i] != c_fw[i]]
        assert not unexpected, (
            f"Settings_ResetDefaults MISMATCH pattern {index}: {unexpected[:8]}"
        )
        assert stock[0x10] == 0x30, f"stock v1.28 +0x10 changed: {stock[0x10]:#x}"
        assert c_fw[0x10] == 0xB1, f"v1.31 +0x10 default != 0xB1: {c_fw[0x10]:#x}"
        assert stock[0x13] == data[0x13], "stock v1.28 must preserve +0x13"
        assert c_fw[0x13] == 0x31, f"v1.31 +0x13 migration marker != 0x31: {c_fw[0x13]:#x}"
    print(f"  PASS: Settings_ResetDefaults matches stock on {len(patterns)} dirty-RAM patterns "
          f"(250 constants, 68 preserved, 6 bitfield RMWs) plus the 2 documented v1.31 deltas!")

def test_stand_tilt_sensors():
    print("Testing Tool_ReadStandSensor / Tool_ReadTiltSensor / IsInStand / IsWakeTriggered...")
    uc = init_uc_with_stock(mclass=True)
    sram_snap = bytes(uc.mem_read(SRAM_BASE, SRAM_SIZE))
    stubs = """
void RCC_APB2PeriphClockCmd(unsigned int p, unsigned char en){}
void RCC_AHBPeriphClockCmd(unsigned int p, unsigned char en){}
void RCC_ADCCLKConfig(unsigned int d){}
void GPIO_Init(unsigned int b, const void *c){}
void GPIO_SetBits(unsigned int b, unsigned short p){}
void GPIO_WriteBit(unsigned int b, unsigned short p, unsigned char v){}
unsigned char GPIO_ReadInputDataBit(unsigned int b, unsigned short p)
{
    return (*(volatile unsigned int *)(b + 8) & p) ? 1 : 0;
}
void DMA_DeInit(unsigned int c){}
void DMA_Init(unsigned int c, const void *d){}
void DMA_Cmd(unsigned int c, unsigned char e){}
void ADC_Init(unsigned int a, const void *c){}
void ADC_TempSensorVrefintCmd(unsigned char e){}
void ADC_RegularChannelConfig(unsigned int a, unsigned char c, unsigned char r, unsigned char s){}
void ADC_DMACmd(unsigned int a, unsigned char e){}
void ADC_ExternalTrigConvCmd(unsigned int a, unsigned char e){}
void ADC_Cmd(unsigned int a, unsigned char e){}
void ADC_ResetCalibration(unsigned int a){}
unsigned char ADC_GetResetCalibrationStatus(unsigned int a){return 0;}
void ADC_StartCalibration(unsigned int a){}
unsigned char ADC_GetCalibrationStatus(unsigned int a){return 0;}
void ADC_SoftwareStartConvCmd(unsigned int a, unsigned char e){}
"""
    c_bin, syms = compile_c_for_uc(["src/adc_cal.c"], stubs)
    uc.mem_write(C_CODE_BASE, c_bin)

    def setup(stand=0, mask=0xFF, hist=0, tilt=1, last=1, cnt=0, pb6=1, pb7=1):
        uc.mem_write(SRAM_BASE, sram_snap)
        uc.mem_write(0x20001E0C, bytes([stand]))
        uc.mem_write(0x20001E0E, struct.pack("<H", mask))
        uc.mem_write(0x20001E10, struct.pack("<H", hist))
        uc.mem_write(0x20001E12, bytes([tilt]))
        uc.mem_write(0x20001E14, struct.pack("<H", last))
        uc.mem_write(0x20001E16, struct.pack("<H", cnt))
        idr = (0x80 if pb7 else 0) | (0x40 if pb6 else 0)
        uc.mem_write(0x40010C08, struct.pack("<I", idr))

    stand_cases = []
    for hist in (0, 1, 0x55, 0x80, 0xFF, 0x7F, 0xFE):
        for mask in (0, 0xFF, 0x0F, 0x80):
            for pb7 in (0, 1):
                stand_cases.append(dict(hist=hist, mask=mask, pb7=pb7))
    for c in stand_cases:
        setup(**c)
        call_thumb(uc, 0x0802F99A)
        stock = bytes(uc.mem_read(0x20001E0C, 0x0A))
        setup(**c)
        call_thumb(uc, syms["Tool_ReadStandSensor"])
        c_fw = bytes(uc.mem_read(0x20001E0C, 0x0A))
        assert stock == c_fw, f"Tool_ReadStandSensor MISMATCH {c}: {stock.hex()} vs {c_fw.hex()}"

    tilt_cases = []
    for last, bit in ((0, 0), (0, 1), (1, 0), (1, 1)):
        for cnt in (0, 1, 5, 6, 7, 50, 51, 52, 65534, 65535):
            tilt_cases.append(dict(last=last, pb6=bit, cnt=cnt))
    for c in tilt_cases:
        setup(last=c["last"], pb6=c["pb6"], cnt=c["cnt"], tilt=1)
        call_thumb(uc, 0x0802F9D8)
        stock = bytes(uc.mem_read(0x20001E12, 0x06))
        setup(last=c["last"], pb6=c["pb6"], cnt=c["cnt"], tilt=1)
        call_thumb(uc, syms["Tool_ReadTiltSensor"])
        c_fw = bytes(uc.mem_read(0x20001E12, 0x06))
        assert stock == c_fw, f"Tool_ReadTiltSensor MISMATCH {c}: {stock.hex()} vs {c_fw.hex()}"

    for state in (0, 1, 2, 0xFF):
        for name, addr, c_name in (("Tool_IsInStand", 0x0802F9CC, "Tool_IsInStand"),
                                   ("Tool_IsWakeTriggered", 0x0802FA1C, "Tool_IsWakeTriggered")):
            setup(stand=state, tilt=state)
            s = call_thumb(uc, addr) & 0xFF
            setup(stand=state, tilt=state)
            c = call_thumb(uc, syms[c_name]) & 0xFF
            assert s == c, f"{name} MISMATCH state={state}: {s} vs {c}"

    setup(mask=0x1234)
    call_thumb(uc, 0x0802F992)
    stock = struct.unpack("<H", uc.mem_read(0x20001E0E, 2))[0]
    setup(mask=0x1234)
    call_thumb(uc, syms["Tool_StandResetWindow"])
    c_fw = struct.unpack("<H", uc.mem_read(0x20001E0E, 2))[0]
    assert stock == c_fw == 0xFF, f"Tool_StandResetWindow MISMATCH: {stock} vs {c_fw}"
    print(f"  PASS: stand ({len(stand_cases)}), tilt ({len(tilt_cases)}), predicate and reset cases match!")

def test_tim6_encoder_irq():
    print("Testing TIM6_IRQHandler (0x080306BC vs src/hal_drivers.c)...")
    uc = init_uc_with_stock()
    sram_snap = bytes(uc.mem_read(SRAM_BASE, SRAM_SIZE))

    orig_beep = bytes(uc.mem_read(0x080309F0, 2))
    uc.mem_write(0x080309F0, b"\x70\x47")

    c_bin, syms = compile_c_for_uc(["src/hal_drivers.c", "reconstruction/clock128.c"],
                                   "void Buzzer_Beep(unsigned char ms) { (void)ms; }")
    uc.mem_write(C_CODE_BASE, c_bin)
    c_fn = syms["TIM6_IRQHandler"]

    cases = [
        (0, 0), # PC10=0 (B=0), rev=0
        (1, 0), # PC10=1 (B=1), rev=0
        (0, 1), # PC10=0 (B=0), rev=1
        (1, 1), # PC10=1 (B=1), rev=1
    ]
    mismatches = 0
    for b_level, rev in cases:
        for is_c in (False, True):
            uc.mem_write(SRAM_BASE, sram_snap)
            uc.mem_write(0x4000100C, struct.pack("<H", 1)) # TIM6 DIER UIE=1
            uc.mem_write(0x40001010, struct.pack("<H", 1)) # TIM6 SR UIF=1
            uc.mem_write(0x20003AF0, bytes([0xFF, 0xFF if b_level else 0x00, 1, b_level]))
            uc.mem_write(0x20000430 + 0x10, bytes([0x10 if rev else 0x00]))
            uc.mem_write(0x20003AAC, b"\x00" * 4)
            # 4 consecutive samples of PC11=0 to debounce falling edge
            idr = 0x0400 if b_level else 0x0000
            uc.mem_write(0x40011008, struct.pack("<I", idr))
            for _ in range(4):
                uc.mem_write(0x40001010, struct.pack("<H", 1))
                call_thumb(uc, c_fn if is_c else 0x080306BC)
            inp = bytes(uc.mem_read(0x20003AAC, 3))
            if not is_c:
                s_inp = inp
            else:
                c_inp = inp
        if s_inp != c_inp:
            print(f"  MISMATCH (B={b_level}, rev={rev}): stock={s_inp.hex()} vs c={c_inp.hex()}")
            mismatches += 1
    uc.mem_write(0x080309F0, orig_beep)
    assert mismatches == 0, f"TIM6_IRQHandler had {mismatches} mismatches"
    print(f"  PASS: TIM6_IRQHandler matched all {len(cases)} cases!")


def test_thermocouple_subroutines_and_sample_switch():
    print("Testing Temp_DisplaySnapFilter / Graph_SampleAndFilter / Heater_ComputePwmDuty / "
          "Heater_CalcPowerAndLimit / TC_Interp / Tip_ThermalGuardCheck / Tip_PowerLimitRamp / ADC_SampleSwitch...")
    # Heater_CalcPowerAndLimit contains Thumb-2 SMULBB/UDIV from stock, so the
    # emulator must model the Cortex-M3, not the generic ARMv7-A profile.
    uc = init_uc_with_stock(mclass=True)
    sram_snap = bytes(uc.mem_read(SRAM_BASE, SRAM_SIZE))

    stubs = """
void Buzzer_Beep(unsigned char ms) { (void)ms; }
void ADC_ProcessDmaWindow(void) {}
void ADC_CalcAvgCurrent(void) {}
void Flash_MarkDirty(void) {}
unsigned char Input_ConsumePressFlag(void) { return 0; }
"""
    srcs = [
        "src/thermocouple.c", "src/pid.c", "src/heater_pwm.c", "src/hal_drivers.c",
        "src/adc_cal.c", "src/tool_state.c", "reconstruction/clock128.c",
        "reconstruction/temperature128.c", "reconstruction/tip_gate128.c",
        "reconstruction/preset128.c", "reconstruction/control128.c",
    ]
    c_bin, syms = compile_c_for_uc(srcs, stubs)
    uc.mem_write(C_CODE_BASE, c_bin)

    def f2u(x):
        return struct.unpack("<I", struct.pack("<f", x))[0]

    def u2f(u):
        return struct.unpack("<f", struct.pack("<I", u & 0xFFFFFFFF))[0]

    # 1. Temp_DisplaySnapFilter (0x0802B07C)
    for dm in (0, 1, 2, 3):
        for q_off in (0, 10, -10):
            for set_t in (250.0, 350.0):
                for st, idle_b in ((0, 0), (0, 1), (1, 1), (2, 0)):
                    base_u = int(q_off + set_t)
                    for t in (base_u - 12.0, base_u - 10.0, base_u - 7.5, base_u - 5.0,
                              base_u - 2.0, float(base_u), base_u + 2.0, base_u + 5.0,
                              base_u + 10.0, base_u + 20.0, base_u + 30.0, base_u + 35.0):
                        res = []
                        for fn in (0x0802B07C, syms["Temp_DisplaySnapFilter"]):
                            uc.mem_write(SRAM_BASE, sram_snap)
                            uc.mem_write(0x20000430 + 0x12E, bytes([dm]))
                            uc.mem_write(0x200018E8, struct.pack("<h", q_off))
                            uc.mem_write(0x20000E4C + 0x20, struct.pack("<f", set_t))
                            uc.mem_write(0x200015C2, bytes([st]))
                            uc.mem_write(0x200015C1, bytes([idle_b]))
                            r = call_thumb(uc, fn, r0=f2u(t))
                            res.append((r, u2f(r)))
                        assert res[0][0] == res[1][0], (
                            f"Temp_DisplaySnapFilter MISMATCH dm={dm} q={q_off} set={set_t} "
                            f"st={st}/{idle_b} t={t}: stock={res[0]} vs c={res[1]}"
                        )

    # 2. Graph_SampleAndFilter (0x0802B1E4)
    for freq in (10, 20, 40, 100):
        for mode in (0, 1):
            for t_raw, dut in ((351.25, 100), (348.75, 500), (362.5, 999)):
                res = []
                for fn in (0x0802B1E4, syms["Graph_SampleAndFilter"]):
                    uc.mem_write(SRAM_BASE, sram_snap)
                    uc.mem_write(0x20000430 + 0x12E, bytes([mode]))
                    uc.mem_write(0x200018E8, struct.pack("<h", 0))
                    uc.mem_write(0x20000E4C + 0x20, struct.pack("<f", 350.0))
                    uc.mem_write(0x200015C2, bytes([0]))
                    uc.mem_write(0x200015C1, bytes([0]))
                    uc.mem_write(0x20000EA8, struct.pack("<H", freq))
                    uc.mem_write(0x20000E4C + 0x70, struct.pack("<f", 0.0))
                    uc.mem_write(0x20000E4C + 0x74, struct.pack("<f", 0.0))
                    outs = []
                    for k in range(12):
                        uc.mem_write(0x20000EB8, struct.pack("<f", t_raw + ((k * 3) % 7) - 3.0))
                        uc.mem_write(0x20000E4C + 0x64, struct.pack("<H", (dut + k * 77) % 1000))
                        call_thumb(uc, fn)
                        outs.append(bytes(uc.mem_read(0x20000E4C + 0x70, 8)))
                    res.append((outs, bytes(uc.mem_read(0x20000EC4, 4)), bytes(uc.mem_read(0x20000EC8, 4))))
                assert res[0] == res[1], f"Graph_SampleAndFilter MISMATCH freq={freq} mode={mode}"

    # 3. Heater_ComputePwmDuty (0x0802B3E0)
    for vbus in (0, 999, 1000, 19999, 20000, 23999, 24000, 24001, 65535):
        for max_w in (1, 10, 20, 24, 25):
            for pid_out, pmax in ((0, 1000), (500, 1000), (1000, 500)):
                res = []
                for fn in (0x0802B3E0, syms["Heater_ComputePwmDuty"]):
                    uc.mem_write(SRAM_BASE, sram_snap)
                    uc.mem_write(0x20000E0E, struct.pack("<H", vbus))
                    uc.mem_write(0x20000430 + 0x12B, bytes([max_w]))
                    uc.mem_write(0x20000E4C + 0x52, bytes([0]))
                    uc.mem_write(0x20000E4C + 0x5C, struct.pack("<H", 0x123))
                    uc.mem_write(0x20000E4C + 0x62, struct.pack("<H", 0))
                    uc.mem_write(0x20000E4C + 0x64, struct.pack("<H", 0))
                    uc.mem_write(0x20000E4C + 0x68, struct.pack("<i", pid_out))
                    uc.mem_write(0x200002E0 + 0x1C, struct.pack("<I", pmax))
                    call_thumb(uc, fn)
                    m = uc.mem_read(0x20000E4C, 0x70)
                    res.append((m[0x52], struct.unpack_from("<HH", m, 0x62)))
                assert res[0] == res[1], f"Heater_ComputePwmDuty MISMATCH v={vbus} w={max_w}: {res}"

    # 4. Heater_CalcPowerAndLimit (0x0802B476). Stock reads its inputs from
    # 0x20000E02 (v_hi/current mA), 0x20000E00 (v_lo/current), 0x20000DFC
    # (i_raw/voltage) and the active preset at 0x200015D4. Earlier cases
    # wrote 0x20000E0E/E10, which stock never reads, so they only exercised
    # the v_hi<900 early return.
    power_cases = [
        # hi,  lo, iraw,  plim, prev, pidout, flags, maxp, tipfac, rms
        (950, 0, 0, 50, 500, 1000, 0x00, 950, 15, 80),   # zero denom keeps p_lim
        (950, 0, 24000, 950, 500, 1000, 0x00, 950, 15, 80),  # nonzero denom
        (950, 0, 1000, 50, 500, 1000, 0x00, 950, 15, 80),
        (0, 0, 24000, 50, 500, 1000, 0x00, 950, 15, 80),  # v_hi<900 early return
        (899, 0, 0, 50, 500, 1000, 0x00, 950, 15, 80),
        (950, 0, 0, 50, 950, 1000, 0x00, 950, 15, 80),   # prev_d>900 path
        (950, 0, 0, 950, 500, 1000, 0x00, 500, 15, 80),  # max_p clamp
        (950, 0, 0, 950, 500, 1000, 0x00, 50, 15, 80),   # min-50 clamp
        (950, 0, 0, 50, 500, 0, 0x00, 950, 15, 80),      # else branch
        (950, 0, 0, 50, 500, 1000, 0x01, 950, 15, 80),   # no-tip skip
        (950, 0, 0, 50, 500, 1000, 0x02, 950, 15, 80),   # Vbus fault early return
        (950, 0, 0, 50, 500, 1000, 0x10, 950, 15, 80),   # thermal guard clamp
        (0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x00, 0xFFFF, 0xFF, 0xFFFF),
    ]
    for (hi, lo, iraw, plim, prev, pidout, flags, maxp, tipfac, rms) in power_cases:
        res = []
        for fn in (0x0802B476, syms["Heater_CalcPowerAndLimit"]):
            uc.mem_write(SRAM_BASE, sram_snap)
            p_addr = 0x20000444
            uc.mem_write(0x200015D4, struct.pack("<I", p_addr))
            uc.mem_write(0x200002E0 + 0x1C, struct.pack("<I", plim))
            uc.mem_write(0x20000E02, struct.pack("<H", hi))
            uc.mem_write(0x20000E00, struct.pack("<H", lo))
            uc.mem_write(0x20000DFC, struct.pack("<H", iraw))
            uc.mem_write(0x20000E0C, struct.pack("<H", rms))
            uc.mem_write(0x20000E4C + 0x58, struct.pack("<H", plim))
            uc.mem_write(0x20000E4C + 0x66, struct.pack("<H", prev))
            uc.mem_write(0x20000E4C + 0x68, struct.pack("<i", pidout))
            uc.mem_write(0x20000E4C + 0x52, bytes([flags]))
            uc.mem_write(0x20000E4C + 0x50, b"\xAA")
            uc.mem_write(0x20000E4C + 0x56, struct.pack("<H", 0xBEEF))
            uc.mem_write(p_addr + 0x1A, struct.pack("<H", maxp))
            uc.mem_write(p_addr + 0x34, bytes([tipfac]))
            call_thumb(uc, fn)
            m = uc.mem_read(0x20000E4C, 0x70)
            res.append((m[0x50], struct.unpack_from("<HH", m, 0x56),
                        struct.unpack_from("<H", m, 0x58)[0],
                        struct.unpack_from("<H", m, 0x66)[0],
                        struct.unpack_from("<I", m, 0x68)[0]))
        assert res[0] == res[1], (
            f"Heater_CalcPowerAndLimit MISMATCH hi={hi} lo={lo} iraw={iraw} "
            f"plim={plim} prev={prev} pid={pidout} flags={flags} maxp={maxp} "
            f"tip={tipfac}: stock={res[0]} vs c={res[1]}"
        )

    # 5. TC_Interp (0x0802B9D8)
    cal_addr = 0x20003800
    cal = (100, 800, 1600, 2400, 3200)
    for raw in (0, 50, 100, 450, 800, 1200, 1600, 2000, 2400, 2800, 3200, 3600):
        res = []
        for fn in (0x0802B9D8, syms["TC_Interp"]):
            uc.mem_write(SRAM_BASE, sram_snap)
            uc.mem_write(cal_addr, struct.pack("<5H", *cal))
            r = call_thumb(uc, fn, r0=raw, r1=cal_addr)
            res.append((r, u2f(r)))
        assert res[0][0] == res[1][0], f"TC_Interp MISMATCH raw={raw}: {res}"

    # 6. Tip_ThermalGuardCheck (0x0802F03C)
    for dut_fill in (0, 750, 950):
        for cur_t, old_t in ((300.0, 299.0), (300.0, 300.0), (300.0, 301.0)):
            for gf in (0, 0x10):
                res = []
                for fn in (0x0802F03C, syms["Tip_ThermalGuardCheck"]):
                    uc.mem_write(SRAM_BASE, sram_snap)
                    uc.mem_write(0x20000EA8, struct.pack("<H", 10))
                    for _ in range(120):
                        uc.mem_write(0x20000EB8, struct.pack("<f", old_t))
                        uc.mem_write(0x20000E4C + 0x64, struct.pack("<H", dut_fill))
                        call_thumb(uc, 0x0802B1E4)
                    uc.mem_write(0x20000E4C + 0x2C, bytes([gf]))
                    uc.mem_write(0x20000EB8, struct.pack("<f", cur_t))
                    uc.mem_write(0x20000EC8, struct.pack("<f", old_t))
                    uc.mem_write(0x20000ECA, struct.pack("<H", 15))
                    call_thumb(uc, fn)
                    res.append((uc.mem_read(0x20000E4C + 0x2C, 1)[0],
                                struct.unpack("<H", uc.mem_read(0x20000ECA, 2))[0],
                                bytes(uc.mem_read(0x20000EC8, 4)),
                                uc.mem_read(0x20000E9E, 1)[0]))
                assert res[0] == res[1], f"Tip_ThermalGuardCheck MISMATCH dut={dut_fill} cur={cur_t}/{old_t}: {res}"

    # 7. Tip_PowerLimitRamp (0x0802F112)
    for vbus in (10, 240, 250):
        for prev_v in (230, 244, 245, 250):
            for val in (0, 3, 20):
                for cnt in (49, 50):
                    for e9e, ea2 in ((0, 1), (1, 0), (0, 0)):
                        res = []
                        for fn in (0x0802F112, syms["Tip_PowerLimitRamp"]):
                            uc.mem_write(SRAM_BASE, sram_snap)
                            uc.mem_write(0x200015C2, bytes([0]))
                            uc.mem_write(0x200015C0 + 6, struct.pack("<H", 5))
                            uc.mem_write(0x20000EC8, struct.pack("<f", 300.0))
                            uc.mem_write(0x20000E0E, struct.pack("<H", vbus))
                            uc.mem_write(0x20000EA6, struct.pack("<H", 0))
                            uc.mem_write(0x20000E9E, bytes([e9e]))
                            uc.mem_write(0x20000EA2, bytes([ea2]))
                            uc.mem_write(0x200015C0 + 8, struct.pack("<H", cnt))
                            uc.mem_write(0x200015C0 + 4, struct.pack("<H", val))
                            uc.mem_write(0x200015C0 + 12, struct.pack("<H", prev_v))
                            call_thumb(uc, fn)
                            tc = uc.mem_read(0x200015C0, 16)
                            res.append(struct.unpack_from("<HHHHH", tc, 4))
                        assert res[0] == res[1], f"Tip_PowerLimitRamp MISMATCH v={vbus} pv={prev_v} err={e9e}/{ea2}: {res}"

    # 8. ADC_SampleSwitch (0x0802B584)
    for idx_tip, tc_raw in ((0, 1450), (0, 2320), (0, 3900), (0, 4095), (1, 1600), (2, 1800)):
        for vbus_mv, iraw in ((24000, 4000), (24000, 8000), (12000, 1000)):
            for state in (0, 1, 2):
                for err_init in (0, 1, 4):
                    res = []
                    for fn in (0x0802B584, syms["ADC_SampleSwitch"]):
                        uc.mem_write(SRAM_BASE, sram_snap)
                        p_addr = 0x20000444 + idx_tip * 56
                        uc.mem_write(0x200015D4, struct.pack("<I", p_addr))
                        uc.mem_write(0x200015C0, bytes([idx_tip, 0, state, idx_tip]))
                        uc.mem_write(0x20000E0E, struct.pack("<H", vbus_mv))
                        uc.mem_write(0x20000E10, struct.pack("<H", iraw))
                        uc.mem_write(0x20000E0C, struct.pack("<H", 80))
                        uc.mem_write(0x20000E9E, bytes([err_init]))
                        uc.mem_write(0x20000E4C + 0x52, bytes([0]))
                        uc.mem_write(0x20000E4C + 0x20, struct.pack("<f", 350.0))
                        uc.mem_write(0x20000430 + 0x12E, bytes([1]))
                        uc.mem_write(0x2000375E, struct.pack("<HH", tc_raw, tc_raw))
                        uc.mem_write(0x2000363C, struct.pack("<HH", 2048, 2048) * 30)
                        uc.mem_write(0x40012C00, b"\x00" * 0x50)
                        call_thumb(uc, fn)
                        m = uc.mem_read(0x20000E4C, 0x80)
                        res.append((
                            uc.mem_read(0x20000E9E, 1)[0],
                            m[0x50], m[0x52],
                            struct.unpack_from("<H", m, 0x62)[0],
                            struct.unpack_from("<i", m, 0x68)[0],
                            bytes(m[0x70:0x78]),
                            struct.unpack("<HH", uc.mem_read(0x40012C3C, 4)),
                        ))
                    assert res[0] == res[1], f"ADC_SampleSwitch MISMATCH tip={idx_tip} raw={tc_raw} v={vbus_mv} st={state} err={err_init}: {res}"
    print("  PASS: All 8 thermocouple/power/sample routines matched stock with bit-exact parity!")


def test_flash_cfg_and_tip_detect_parity():
    print("Testing Settings_ResetDefaults (dirty RAM) / Flash_WaitForLastOperation / ADC_ResetTcFilter / "
          "Tip_SampleResistance / Tip_DetectModel / Tool_DetectInit...")
    import random
    uc = init_uc_with_stock(mclass=True)
    sram_snap = bytes(uc.mem_read(SRAM_BASE, SRAM_SIZE))

    stubs = """
void Buzzer_Beep(unsigned char ms) { (void)ms; }
void ADC_ProcessDmaWindow(void) {}
void ADC_CalcAvgCurrent(void) {}
unsigned char Input_ConsumePressFlag(unsigned char c) { (void)c; return 0; }
"""
    srcs = [
        "src/flash_cfg.c", "src/thermocouple.c", "src/pid.c", "src/heater_pwm.c",
        "src/hal_drivers.c", "src/adc_cal.c", "src/tool_state.c",
        "reconstruction/clock128.c", "reconstruction/temperature128.c",
        "reconstruction/tip_gate128.c", "reconstruction/preset128.c",
        "reconstruction/control128.c",
    ]
    c_bin, syms = compile_c_for_uc(srcs, stubs)
    uc.mem_write(C_CODE_BASE, c_bin)

    # 1. Settings_ResetDefaults (0x080322B8) on dirty RAM
    rng = random.Random(0x128)
    patterns = [
        bytes([0x00]) * 324,
        bytes([0xFF]) * 324,
        bytes([0xA5]) * 324,
        bytes([0x5A]) * 324,
    ] + [bytes(rng.getrandbits(8) for _ in range(324)) for _ in range(20)]
    for idx, pat in enumerate(patterns):
        res = []
        for fn in (0x080322B8, syms["Settings_ResetDefaults"]):
            uc.mem_write(SRAM_BASE, sram_snap)
            uc.mem_write(0x20000430, pat)
            call_thumb(uc, fn)
            res.append(bytes(uc.mem_read(0x20000430, 324)))
        unexpected = [(hex(i), res[0][i], res[1][i])
                      for i in range(324) if i not in (0x10, 0x13) and res[0][i] != res[1][i]]
        assert not unexpected, f"Settings_ResetDefaults MISMATCH on pattern {idx}: {unexpected[:8]}"
        assert res[0][0x10] == 0x30 and res[1][0x10] == 0xB1, "v1.31 +0x10 delta missing"
        assert res[1][0x13] == 0x31, "v1.31 +0x13 migration marker missing"

    # 2. Flash_WaitForLastOperation (0x080330EC)
    for sr in (0x00, 0x01, 0x04, 0x10, 0x14, 0x20, 0x34):
        for tmo in (0, 1, 5):
            res = []
            for fn in (0x080330EC, syms["Flash_WaitForLastOperation"]):
                uc.mem_write(SRAM_BASE, sram_snap)
                uc.mem_write(0x4002200C, struct.pack("<I", sr))
                r = call_thumb(uc, fn, r0=tmo) & 0xFF
                res.append(r)
            assert res[0] == res[1], f"Flash_WaitForLastOperation MISMATCH sr={sr:#x} tmo={tmo}: {res}"

    # 3. ADC_ResetTcFilter (0x0802E8A4) on dirty RAM
    for fill in (0x00, 0xFF, 0xA5, 0x5A):
        res = []
        for fn in (0x0802E8A4, syms["ADC_ResetTcFilter"]):
            uc.mem_write(SRAM_BASE, sram_snap)
            uc.mem_write(0x20000E4C, bytes([fill]) * 0x120)
            call_thumb(uc, fn)
            res.append(bytes(uc.mem_read(0x20000E4C, 0x120)))
        assert res[0] == res[1], f"ADC_ResetTcFilter MISMATCH fill={fill:#x}"

    # 4. Tip_SampleResistance (0x0802F65E)
    for hw in (0x0135, 0x0136, 0x0140):
        for pol in (0, 1):
            for cnt in (0, 5, 6, 7):
                res = []
                for fn in (0x0802F65E, syms["Tip_SampleResistance"]):
                    uc.mem_write(SRAM_BASE, sram_snap)
                    uc.mem_write(0x20000562, struct.pack("<H", hw))
                    uc.mem_write(0x20001E20, bytes([pol]))
                    uc.mem_write(0x20001A30 + 0x42, bytes([cnt]))
                    uc.mem_write(0x20001A30 + 0x41, bytes([0]))
                    call_thumb(uc, fn)
                    res.append(bytes(uc.mem_read(0x20001A30 + 0x40, 4)))
                assert res[0] == res[1], f"Tip_SampleResistance MISMATCH hw={hw:#x} pol={pol} cnt={cnt}: {res}"

    # 5. Tip_DetectModel (0x0802F6C4)
    for s_tip in (0, 1, 2, 3, 4, 5):
        for id_avg, res_avg, pol_err in (
                (100, 2000, 0), (160, 2000, 0), (300, 1500, 0),
                (300, 3000, 0), (300, 8000, 0), (300, 2000, 1)):
            res = []
            for fn in (0x0802F6C4, syms["Tip_DetectModel"]):
                uc.mem_write(SRAM_BASE, sram_snap)
                uc.mem_write(0x20000430 + 0x0E, bytes([s_tip]))
                uc.mem_write(0x200015C0, bytes([5]))
                uc.mem_write(0x20001A30 + 0x41, bytes([pol_err]))
                uc.mem_write(0x20001A30 + 0x44, struct.pack("<HH", id_avg, res_avg))
                r = call_thumb(uc, fn) & 0xFF
                res.append((r, uc.mem_read(0x200015C0, 1)[0]))
            assert res[0] == res[1], f"Tip_DetectModel MISMATCH s_tip={s_tip} id={id_avg} res={res_avg} pol={pol_err}: {res}"

    # 6. Tool_DetectInit (0x0802F5A0)
    for fill in (0x00, 0xFF, 0xA5):
        res = []
        for fn in (0x0802F5A0, syms["Tool_DetectInit"]):
            uc.mem_write(SRAM_BASE, sram_snap)
            uc.mem_write(0x20001A30, bytes([fill]) * 0x54)
            uc.mem_write(0x200015C0, bytes([fill]))
            call_thumb(uc, fn)
            res.append((uc.mem_read(0x200015C0, 1)[0], bytes(uc.mem_read(0x20001A30, 0x54))))
        assert res[0] == res[1], f"Tool_DetectInit MISMATCH fill={fill:#x}"

    print("  PASS: Settings_ResetDefaults, Flash_WaitForLastOperation, ADC_ResetTcFilter, "
          "Tip_SampleResistance, Tip_DetectModel, and Tool_DetectInit matched stock!")


def test_comm_input_flash_heater_parity():
    print("\n=== Testing comm.c, input.c, flash_cfg.c & heater_pwm.c Parity ===")
    import random
    uc = init_uc_with_stock(mclass=True)
    uc.mem_map(0x1FFFF000, 0x1000)      # OB_BASE (0x1FFFF800)
    uc.mem_map(0x42000000, 0x100000)    # Peripheral bit-band alias (0x420D8600 / 0x420E0020)
    sram_snap = bytes(uc.mem_read(SRAM_BASE, SRAM_SIZE))

    stubs = """
#include <stdint.h>
void ADC_ReadVddAndAmbient(void) {}
void ADC_ApplyStandGainComp(void) {}
void OS_DelayMs(uint16_t ms) { (void)ms; }
void LCD_Fill(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1, uint16_t color) {
    (void)x0; (void)y0; (void)x1; (void)y1; (void)color;
}
void LCD_ShowString(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint8_t size,
                    const char *str, uint16_t fg, uint16_t bg, uint8_t mode) {
    (void)x; (void)y; (void)w; (void)h; (void)size; (void)str; (void)fg; (void)bg; (void)mode;
}
void OS_EnterCritical(void) {}
void OS_ExitCritical(void) {}
"""
    srcs = [
        "src/comm.c", "src/input.c", "src/flash_cfg.c", "src/heater_pwm.c",
        "src/thermocouple.c", "src/pid.c", "src/hal_drivers.c",
        "src/adc_cal.c", "src/tool_state.c", "src/buzzer.c",
        "reconstruction/clock128.c", "reconstruction/temperature128.c",
        "reconstruction/tip_gate128.c", "reconstruction/preset128.c",
        "reconstruction/control128.c",
    ]
    c_bin, syms = compile_c_for_uc(srcs, stubs)
    uc.mem_write(C_CODE_BASE, c_bin)

    # 1. Fan_SetPWM (0x0803685A), TIM1_SetDuty (0x0802E63E), TIM0_SetFreq (0x0802E6FC), Heater_EmergencyOff (0x0802E390)
    for duty in (0, 1, 25, 50, 75, 100, 200):
        for arr in (75, 100, 1000):
            res = []
            for fn in (0x0803685A, syms["Fan_SetPWM"]):
                uc.mem_write(SRAM_BASE, sram_snap)
                uc.mem_write(0x20003ABA, struct.pack("<H", arr))
                uc.mem_write(0x40000040, struct.pack("<I", 0))
                call_thumb(uc, fn, r0=duty)
                res.append(struct.unpack("<I", uc.mem_read(0x40000040, 4))[0])
            assert res[0] == res[1], f"Fan_SetPWM MISMATCH duty={duty} arr={arr}: {res}"

            res2 = []
            for fn in (0x0802E63E, syms["TIM1_SetDuty"]):
                uc.mem_write(SRAM_BASE, sram_snap)
                uc.mem_write(0x20003AD2, struct.pack("<H", arr))
                uc.mem_write(0x40000440, struct.pack("<I", 0))
                call_thumb(uc, fn, r0=duty)
                res2.append(struct.unpack("<I", uc.mem_read(0x40000440, 4))[0])
            assert res2[0] == res2[1], f"TIM1_SetDuty MISMATCH duty={duty} arr={arr}: {res2}"

    for freq_hz in (50, 100, 200, 373, 500):
        for pid_freq in (50, 200, 373):
            res = []
            for fn in (0x0802E6FC, syms["TIM0_SetFreq"]):
                uc.mem_write(SRAM_BASE, sram_snap)
                uc.mem_write(0x20001A74, struct.pack("<H", pid_freq))
                uc.mem_write(0x40012C00, bytes(0x50))
                call_thumb(uc, fn, r0=freq_hz)
                res.append((
                    struct.unpack("<H", uc.mem_read(0x20003AD0, 2))[0],
                    bytes(uc.mem_read(0x40012C2C, 0x18)),
                ))
            assert res[0] == res[1], f"TIM0_SetFreq MISMATCH freq_hz={freq_hz} pid_freq={pid_freq}: {res}"

    for val in (0, 1, 5):
        res = []
        for fn in (0x0802E390, syms["Heater_EmergencyOff"]):
            uc.mem_write(0x40010C10, bytes(8))
            call_thumb(uc, fn, r0=val)
            res.append(bytes(uc.mem_read(0x40010C10, 8)))
        assert res[0] == res[1], f"Heater_EmergencyOff MISMATCH val={val}: {res}"

    # 2. Hardware_PostInit (0x0803684A) and UART_Init (0x080369B0) MMIO write sequences
    for hw_ver in (0x0135, 0x0136):
        traces = []
        for fn in (0x0803684A, syms["Hardware_PostInit"]):
            uc.mem_write(SRAM_BASE, sram_snap)
            uc.mem_write(0x20000562, struct.pack("<H", hw_ver))
            uc.mem_write(0x40000000, bytes(0x60))
            uc.mem_write(0x40000800, bytes(0x60))
            mmio = []
            def _hw_hook(u, access, address, size, value, user_data):
                if 0x40000000 <= address < 0x40030000:
                    mmio.append((address, size, value & ((1 << (size * 8)) - 1)))
            h = uc.hook_add(UC_HOOK_MEM_WRITE, _hw_hook)
            call_thumb(uc, fn)
            uc.hook_del(h)
            traces.append((mmio, struct.unpack("<H", uc.mem_read(0x20003ABA, 2))[0]))
        assert traces[0] == traces[1], f"Hardware_PostInit MISMATCH hw_ver={hw_ver:#x}:\n  stock={traces[0]}\n  c={traces[1]}"

    for baud in (9600, 115200):
        traces = []
        for fn in (0x080369B0, syms["UART_Init"]):
            uc.mem_write(SRAM_BASE, sram_snap)
            uc.mem_write(0x40021000, struct.pack("<III", 0x03030003, 0x001D040A, 0))
            uc.mem_write(0x4002100C, bytes(0x14))
            uc.mem_write(0x40010800, bytes(0x20))
            uc.mem_write(0x40013800, bytes(0x20))
            uc.mem_write(0x40020000, bytes(0x80))
            mmio = []
            def _uart_hook(u, access, address, size, value, user_data):
                if 0x40000000 <= address < 0x40030000:
                    mmio.append((address, size, value & ((1 << (size * 8)) - 1)))
            h = uc.hook_add(UC_HOOK_MEM_WRITE, _uart_hook)
            call_thumb(uc, fn, r0=baud)
            uc.hook_del(h)
            traces.append(mmio)
        assert traces[0] == traces[1], f"UART_Init MISMATCH baud={baud}:\n  stock={traces[0]}\n  c={traces[1]}"

    # 3. Comm_HandleFrame (0x08036E20) & UART_CheckRxIdle (0x080369F0)
    frames = [
        b"sys?;",
        b"SYS?ALL;",
        b"sys+deinit;",
        b"sys+psave;",
        b"sys+unknown;",
        b"  SYS+PSAVE;sys+deinit;",
        b";",
        b"invalid",
        b"A" * 305 + b";",
    ]
    for frame in frames:
        for echo in (0, 1):
            res = []
            for fn in (0x08036E20, syms["Comm_HandleFrame"]):
                uc.mem_write(SRAM_BASE, sram_snap)
                rx_addr = 0x20006000
                tx_buf = 0x20006200
                tx_ctx = 0x20006400
                uc.mem_write(rx_addr, frame)
                uc.mem_write(tx_buf, bytes(256))
                uc.mem_write(tx_ctx, struct.pack("<IHH", tx_buf, 0, 128))
                call_thumb(uc, fn, r0=rx_addr, r1=len(frame), r2=tx_ctx, r3=echo)
                _, tx_len, tx_cap_out = struct.unpack("<IHH", uc.mem_read(tx_ctx, 8))
                res.append((
                    tx_len, tx_cap_out,
                    bytes(uc.mem_read(tx_buf, 128)),
                    bytes(uc.mem_read(0x20000430, 0x144)),
                ))
            # "sys+deinit" runs Settings_ResetDefaults, so the two documented
            # v1.31 defaults (+0x10 theme/scald, +0x13 migration marker) differ
            # from stock v1.28 while every other response byte must match.
            assert res[0][:3] == res[1][:3], f"Comm_HandleFrame MISMATCH frame={frame!r} echo={echo}"
            s0, s1 = res[0][3], res[1][3]
            unexpected = [(hex(i), s0[i], s1[i]) for i in range(0x144)
                          if i not in (0x10, 0x13) and s0[i] != s1[i]]
            assert not unexpected, (
                f"Comm_HandleFrame settings MISMATCH frame={frame!r} echo={echo}: {unexpected[:8]}"
            )

    # Comm_HandleFrame early-return / low-capacity edge cases (bypass trailing tx->len==0 check)
    for frame in (b"SYS?ALL;", b"SYS+PSAVE;", b"SYS_PSAVE;", b"badcmd;"):
        for tx_cap in (0, 1):
            for echo in (0, 1):
                res = []
                for fn in (0x08036E20, syms["Comm_HandleFrame"]):
                    uc.mem_write(SRAM_BASE, sram_snap)
                    rx_addr = 0x20006000
                    tx_buf = 0x20006200
                    tx_ctx = 0x20006400
                    uc.mem_write(rx_addr, frame)
                    uc.mem_write(tx_buf, b"\xEE" * 32)
                    uc.mem_write(tx_ctx, struct.pack("<IHH", tx_buf, 0, tx_cap))
                    call_thumb(uc, fn, r0=rx_addr, r1=len(frame), r2=tx_ctx, r3=echo)
                    _, tx_len, out_cap = struct.unpack("<IHH", uc.mem_read(tx_ctx, 8))
                    res.append((
                        tx_len, out_cap,
                        bytes(uc.mem_read(tx_buf, 32)),
                        bytes(uc.mem_read(0x20000430, 0x144)),
                    ))
                assert res[0] == res[1], (
                    f"Comm_HandleFrame edge MISMATCH frame={frame!r} cap={tx_cap} echo={echo}: "
                    f"stock={res[0][:2]} c={res[1][:2]}"
                )

    # Comm_StrChr (0x08030F70), Comm_FindStr (0x0803720C), Comm_MatchPrefix (0x080371E4)
    str_addr = 0x20006000
    needle_addr = 0x20006100
    for hay, ch in ((b"SYS+PSAVE;\x00", ord("+")),
                    (b"SYS+PSAVE;\x00", ord(";")),
                    (b"SYS+PSAVE;\x00", 0),
                    (b"SYS+PSAVE;\x00", ord("Z")),
                    (b"\x00", 0),
                    (b"\x00", ord("a")),
                    (b"abc\x00", 0x100 | ord("b"))):
        outs = []
        for fn in (0x08030F70, syms["Comm_StrChr"]):
            uc.mem_write(SRAM_BASE, sram_snap)
            uc.mem_write(str_addr, hay)
            ret = call_thumb(uc, fn, r0=str_addr, r1=ch)
            outs.append(None if ret == 0 else ret - str_addr)
        assert outs[0] == outs[1], f"Comm_StrChr MISMATCH hay={hay!r} ch={ch:#x}: {outs}"

    for hay, needle in ((b"HELLO SYS+PSAVE;\x00", b"SYS\x00"),
                        (b"SSYS\x00", b"SYS\x00"),
                        (b"HELLO\x00", b"\x00"),
                        (b"HELLO\x00", b"LO\x00"),
                        (b"HELLO\x00", b"LONGER\x00"),
                        (b"\x00", b"\x00"),
                        (b"\x00", b"a\x00"),
                        (b"ababc\x00", b"abc\x00")):
        outs = []
        for fn in (0x0803720C, syms["Comm_FindStr"]):
            uc.mem_write(SRAM_BASE, sram_snap)
            uc.mem_write(str_addr, hay)
            uc.mem_write(needle_addr, needle)
            ret = call_thumb(uc, fn, r0=str_addr, r1=needle_addr)
            outs.append(None if ret == 0 else ret - str_addr)
        assert outs[0] == outs[1], f"Comm_FindStr MISMATCH hay={hay!r} needle={needle!r}: {outs}"

    for a, b, n in ((b"SYS?ALL;\x00", b"SYS?\x00", 4),
                    (b"SYS?ALL;\x00", b"SYS+\x00", 4),
                    (b"SY\x00", b"SYS\x00", 3),
                    (b"SYS\x00", b"SY\x00", 3),
                    (b"ABC\x00", b"XYZ\x00", 0),
                    (b"\x00", b"\x00", 1),
                    (b"AB\x00", b"AB\x00", 5)):
        outs = []
        for fn in (0x080371E4, syms["Comm_MatchPrefix"]):
            uc.mem_write(SRAM_BASE, sram_snap)
            uc.mem_write(str_addr, a)
            uc.mem_write(needle_addr, b)
            outs.append(call_thumb(uc, fn, r0=str_addr, r1=needle_addr, r2=n))
        assert outs[0] == outs[1], f"Comm_MatchPrefix MISMATCH a={a!r} b={b!r} n={n}: {outs}"

    for cndtr, last_len, last_tick, cur_tick in (
            (128, 0, 10, 12), (120, 0, 10, 12), (120, 8, 10, 12), (120, 8, 10, 15), (120, 8, 10, 16)):
        res = []
        for fn in (0x080369F0, syms["UART_CheckRxIdle"]):
            uc.mem_write(SRAM_BASE, sram_snap)
            uc.mem_write(0x40020058 + 4, struct.pack("<I", cndtr))
            uc.mem_write(0x20003ABC, struct.pack("<II", last_tick, last_len))
            uc.mem_write(0x20003ACC, struct.pack("<I", cur_tick))
            r = call_thumb(uc, fn) & 0xFFFF
            res.append((r, bytes(uc.mem_read(0x20003ABC, 8))))
        assert res[0] == res[1], f"UART_CheckRxIdle MISMATCH cndtr={cndtr} last_len={last_len}: {res}"

    # 4. Tool_SensorGpioInit / Input_Init (0x0802F900), Encoder_Init (0x0802C800), Input_ReadKeyEvent (0x0802CA38), Input_ConsumePressFlag (0x0802CA56)
    for stock_addr, c_sym in ((0x0802F900, "Tool_SensorGpioInit"), (0x0802C800, "Encoder_Init")):
        traces = []
        for fn in (stock_addr, syms[c_sym]):
            uc.mem_write(0x40010800, bytes(0x20))
            uc.mem_write(0x40010C00, bytes(0x20))
            uc.mem_write(0x40011000, bytes(0x20))
            uc.mem_write(0x40001000, bytes(0x40))
            uc.mem_write(0x40021018, bytes(8))
            mmio = []
            def _in_hook(u, access, address, size, value, user_data):
                if 0x40000000 <= address < 0x40030000:
                    mmio.append((address, size, value & ((1 << (size * 8)) - 1)))
            h = uc.hook_add(UC_HOOK_MEM_WRITE, _in_hook)
            uc.ctl_remove_cache(0x08000000, 0x08100000)
            call_thumb(uc, fn)
            uc.hook_del(h)
            traces.append(mmio)
        assert traces[0] == traces[1], f"{c_sym} ({stock_addr:#x}) MISMATCH:\n  stock={traces[0]}\n  c={traces[1]}"

    for ev_rdy, key_code, press_done, clr in ((0, 1, 2, 0), (1, 4, 2, 1), (1, 8, 0, 0)):
        res = []
        for fn_ev, fn_con in ((0x0802CA38, 0x0802CA56), (syms["Input_ReadKeyEvent"], syms["Input_ConsumePressFlag"])):
            uc.mem_write(SRAM_BASE, sram_snap)
            uc.mem_write(0x20003AAC, bytes([ev_rdy, key_code, press_done]))
            r_con = call_thumb(uc, fn_con, r0=clr) & 0xFF
            out_buf = 0x20006000
            uc.mem_write(out_buf, b"\xFF\xFF")
            call_thumb(uc, fn_ev, r0=out_buf)
            res.append((r_con, bytes(uc.mem_read(out_buf, 2)), bytes(uc.mem_read(0x20003AAC, 3))))
        assert res[0] == res[1], f"Input_ReadKeyEvent/ConsumePressFlag MISMATCH: {res}"

    # Input_PollKeys (0x0802C950) across short-release, long-press (100 ticks), and external keys
    for ext_en in (0, 1):
        for idr_a, idr_b, prev_bits, hold_ticks in (
            (0x8000, 0x7000, 0, 0),     # idle
            (0x0000, 0x7000, 0, 0),     # PA15 pressed first tick
            (0x0000, 0x7000, 1, 50),    # PA15 held < 100 ticks
            (0x0000, 0x7000, 1, 100),   # PA15 held == 100 ticks (long press)
            (0x0000, 0x7000, 1, 101),   # PA15 held > 100 ticks
            (0x8000, 0x7000, 1, 40),    # PA15 short release
            (0x8000, 0x3000, 2, 100),   # PB14 held == 100 ticks
        ):
            res = []
            for fn in (0x0802C950, syms["Input_PollKeys"]):
                uc.mem_write(SRAM_BASE, sram_snap)
                uc.mem_write(0x20000572, bytes([ext_en]))
                uc.mem_write(0x40010808, struct.pack("<I", idr_a))
                uc.mem_write(0x40010C08, struct.pack("<I", idr_b))
                uc.mem_write(0x40011008, struct.pack("<I", 0))
                uc.mem_write(0x20003AAC, bytes(0x10))
                uc.mem_write(0x20003AAC + 9, bytes([prev_bits]))
                uc.mem_write(0x20003AAC + 12, struct.pack("<H", hold_ticks))
                call_thumb(uc, fn)
                res.append((
                    bytes(uc.mem_read(0x20003AAC, 0x10)),
                    bytes(uc.mem_read(0x20003B04, 1)),
                ))
            assert res[0] == res[1], (
                f"Input_PollKeys MISMATCH ext={ext_en} idr_a={idr_a:#x} idr_b={idr_b:#x} "
                f"prev={prev_bits} hold={hold_ticks}: {res}"
            )

    # UART_SendDma (0x080369C0), UART_PollComm (0x08036A2E), BKP_WriteBootFlag (0x08036B70), BKP_ClockEnable (0x08036B8E)
    for fn_stock, fn_c, arg0 in (
        (0x080369C0, syms["UART_SendDma"], 12),
        (0x08036B70, syms["BKP_WriteBootFlag"], 0xEEEE),
        (0x08036B8E, syms["BKP_ClockEnable"], 0),
    ):
        traces = []
        for fn in (fn_stock, fn_c):
            uc.mem_write(0x40020044, bytes(0x14))
            uc.mem_write(0x40007000, bytes(8))
            uc.mem_write(0x40006C00, bytes(0x10))
            uc.mem_write(0x4002101C, bytes(4))
            mmio = []
            def _comm_hook(u, access, address, size, value, user_data):
                if 0x40000000 <= address < 0x40030000:
                    mmio.append((address, size, value & ((1 << (size * 8)) - 1)))
            h = uc.hook_add(UC_HOOK_MEM_WRITE, _comm_hook)
            uc.ctl_remove_cache(0x08000000, 0x08100000)
            call_thumb(uc, fn, r0=arg0)
            uc.hook_del(h)
            traces.append(mmio)
        assert traces[0] == traces[1], f"Comm helper {fn_stock:#x} MISMATCH:\n  stock={traces[0]}\n  c={traces[1]}"

    # Flash_MarkDirty (0x08032690) and Flash_SaveIfDirty (0x08032650)
    for dirty in (0, 1):
        traces = []
        for fn_mark, fn_save in ((0x08032690, 0x08032650), (syms["Flash_MarkDirty"], syms["Flash_SaveIfDirty"])):
            uc.mem_write(SRAM_BASE, sram_snap)
            uc.mem_write(0x40022000, bytes(0x24))
            uc.mem_write(0x40010C10, bytes(8))
            if dirty:
                call_thumb(uc, fn_mark)
            else:
                uc.mem_write(0x20000430 + 0x140, b"\x00")
            mmio = []
            def _save_hook(u, access, address, size, value, user_data):
                if (0x40000000 <= address < 0x40030000) or (0x0800B800 <= address < 0x0800BA00):
                    mmio.append((address, size, value & ((1 << (size * 8)) - 1)))
            h = uc.hook_add(UC_HOOK_MEM_WRITE, _save_hook)
            uc.ctl_remove_cache(0x08000000, 0x08100000)
            call_thumb(uc, fn_save)
            uc.hook_del(h)
            traces.append((mmio, uc.mem_read(0x20000430 + 0x140, 1)[0]))
        assert traces[0] == traces[1], f"Flash_SaveIfDirty MISMATCH dirty={dirty}"

    # 5. Flash & BKP low-level helpers in src/flash_cfg.c
    for sr in (0x00, 0x04):
        for fn_stock, fn_c, arg0, arg1 in (
            (0x08032E5C, syms["PWR_BackupAccessCmd"], 1, 0),
            (0x08032E62, syms["BKP_WriteBackupRegister"], 4, 0x55AA),
            (0x08032EA0, syms["BKP_TamperPinCmd"], 1, 0),
            (0x08032EAC, syms["Flash_SetLatency"], 2, 0),
            (0x08032EBC, syms["Flash_PrefetchBufferCmd"], 0x10, 0),
            (0x08032ED0, syms["Flash_Unlock"], 0, 0),
            (0x08032EE2, syms["Flash_Lock"], 0, 0),
            (0x08032EF0, syms["Flash_ErasePage"], 0x0800B800, 0),
            (0x08032FA2, syms["Flash_ProgramHalfWord"], 0x20006500, 0x1234),
            (0x08032F2A, syms["Flash_EraseOptionBytes"], 0, 0),
            (0x08032FDA, syms["Flash_OptionByteProgram"], 0x000F, 0),
            (0x08033072, syms["Flash_OptionByteRead"], 1, 0),
        ):
            traces = []
            for fn in (fn_stock, fn_c):
                uc.mem_write(0x40022000, bytes(0x24))
                uc.mem_write(0x4002200C, struct.pack("<I", sr))
                uc.mem_write(0x1FFFF800, bytes(0x20))
                uc.mem_write(0x20006500, b"\xFF\xFF")
                mmio = []
                def _fl_hook(u, access, address, size, value, user_data):
                    if (0x40000000 <= address < 0x42100000) or (0x1FFFF800 <= address < 0x1FFFF820):
                        mmio.append((address, size, value & ((1 << (size * 8)) - 1)))
                h = uc.hook_add(UC_HOOK_MEM_WRITE, _fl_hook)
                uc.ctl_remove_cache(0x08000000, 0x08100000)
                call_thumb(uc, fn, r0=arg0, r1=arg1)
                uc.hook_del(h)
                traces.append(mmio)
            assert traces[0] == traces[1], f"Flash/BKP helper {fn_stock:#x} MISMATCH sr={sr:#x}:\n  stock={traces[0]}\n  c={traces[1]}"

    print("  PASS: comm.c, input.c, flash_cfg.c, and heater_pwm.c matched stock 1-for-1!")


def test_rtos_libc_and_sprintf_parity():
    print("[20/20] Testing rtos_libc.c (tc22_abs, tc22_memcpy_impl, tc22_strcpy_impl, tc22_strlen, tc22_sprintf)...")
    uc = init_uc_with_stock()
    c_bin, syms = compile_c_for_uc(["src/rtos_libc.c"])
    uc.mem_write(C_CODE_BASE, c_bin)
    sram_snap = bytes(uc.mem_read(SRAM_BASE, SRAM_SIZE))

    # 1. tc22_abs (0x0802B9CE)
    for v in (0, 1, -1, 42, -42, 123456, -123456, 0x7FFFFFFF, -0x7FFFFFFF):
        r_s = call_thumb(uc, 0x0802B9CE, r0=v & 0xFFFFFFFF)
        r_c = call_thumb(uc, syms["tc22_abs"], r0=v & 0xFFFFFFFF)
        assert r_s == r_c, f"tc22_abs({v}) MISMATCH: stock={r_s} c={r_c}"

    # 2. tc22_memcpy_impl vs stock __aeabi_memcpy (0x0802B928)
    for length in (0, 1, 3, 4, 7, 16, 31, 64):
        for align_d in (0, 1, 2, 3):
            for align_s in (0, 1, 2, 3):
                src_bytes = bytes((i * 7 + 13) & 0xFF for i in range(length + 8))
                results = []
                for fn in (0x0802B928, syms["tc22_memcpy_impl"]):
                    uc.mem_write(0x20006000, b"\xAA" * 128)
                    uc.mem_write(0x20006100 + align_s, src_bytes)
                    call_thumb(uc, fn, r0=0x20006000 + align_d, r1=0x20006100 + align_s, r2=length)
                    results.append(bytes(uc.mem_read(0x20006000, 96)))
                assert results[0] == results[1], f"tc22_memcpy_impl MISMATCH len={length} align=({align_d},{align_s})"

    # 3. tc22_strcpy_impl vs stock strcpy (0x0802BBEC)
    for s_val in (b"\x00", b"A\x00", b"TC22\x00", b"V1.28_20260509_LONG_STRING\x00"):
        for align_d in (0, 1, 2, 3):
            for align_s in (0, 1, 2, 3):
                results = []
                for fn in (0x0802BBEC, syms["tc22_strcpy_impl"]):
                    uc.mem_write(0x20006000, b"\x55" * 96)
                    uc.mem_write(0x20006100 + align_s, s_val)
                    ret = call_thumb(uc, fn, r0=0x20006000 + align_d, r1=0x20006100 + align_s)
                    assert ret == 0x20006000 + align_d
                    results.append(bytes(uc.mem_read(0x20006000, 64)))
                assert results[0] == results[1], f"tc22_strcpy_impl MISMATCH s={s_val!r}"

    # 4. tc22_strlen vs stock strlen (0x0802DE14)
    for s_val in (b"\x00", b"X\x00", b"1234\x00", b"Hello TC22 Soldering Station!\x00"):
        for align_s in (0, 1, 2, 3):
            uc.mem_write(0x20006100 + align_s, s_val)
            r_s = call_thumb(uc, 0x0802DE14, r0=0x20006100 + align_s)
            r_c = call_thumb(uc, syms["tc22_strlen"], r0=0x20006100 + align_s)
            assert r_s == r_c == len(s_val) - 1, f"tc22_strlen MISMATCH s={s_val!r}: stock={r_s} c={r_c}"

    # 5. tc22_sprintf vs stock __2sprintf (0x0802A0D8) across integer, string, and float formats
    f_val = struct.unpack("<Q", struct.pack("<d", 25.4))[0]
    f_lo, f_hi = f_val & 0xFFFFFFFF, (f_val >> 32) & 0xFFFFFFFF
    fmt_cases = [
        (b"%03d\x00", 0, 0, []),
        (b"%03d\x00", 350, 0, []),
        (b"%3d\x00", 5, 0, []),
        (b"%3d\x00", 450, 0, []),
        (b"E:%02d\x00", 1, 0, []),
        (b"S1:%d;S2:%d;\r\n\x00", 1, 0, []),
        (b"T1:%d;%d;%d;\r\n\x00", 320, 350, [45]),
        (b"%s_%d\x00", 0x20006200, 28, []),
        (b"%.1f\x00", f_lo, f_hi, []),
        (b"%.2fV\x00", f_lo, f_hi, []),
    ]
    for fmt_bytes, r2_val, r3_val, stack_words in fmt_cases:
        outputs = []
        for fn in (0x0802A0D8, syms["tc22_sprintf"]):
            uc.mem_write(SRAM_BASE, sram_snap)
            uc.mem_write(0x20006000, b"\x00" * 128)
            uc.mem_write(0x20006100, fmt_bytes)
            uc.mem_write(0x20006200, b"TC22\x00")
            for idx, sw in enumerate(stack_words):
                uc.mem_write(0x20003F00 + idx * 4, struct.pack("<I", sw & 0xFFFFFFFF))
            ret = call_thumb(uc, fn, r0=0x20006000, r1=0x20006100, r2=r2_val, r3=r3_val, sp=0x20003F00)
            out_str = bytes(uc.mem_read(0x20006000, 64)).split(b"\x00", 1)[0]
            outputs.append((ret, out_str))
        assert outputs[0] == outputs[1], f"tc22_sprintf MISMATCH fmt={fmt_bytes!r}: stock={outputs[0]} c={outputs[1]}"

    print("  PASS: rtos_libc.c functions and tc22_sprintf matched stock 1-for-1!")


if __name__ == "__main__":
    test_ntc_raw_to_temp()
    test_pid_compute()
    test_adc_calc_rms_power()
    test_adc_power_telemetry()
    test_tool_state_machine()
    test_thermocouple_and_pid_step()
    test_heater_pwm()
    test_adc_sample_and_filter()
    test_adc_init_sequences()
    test_hal_adc_dma_gpio_helpers()
    test_tim0_init_sequence()
    test_exti_usart_rcc_helpers()
    test_buzzer_helpers()
    test_settings_reset_defaults()
    test_stand_tilt_sensors()
    test_tim6_encoder_irq()
    test_thermocouple_subroutines_and_sample_switch()
    test_flash_cfg_and_tip_detect_parity()
    test_comm_input_flash_heater_parity()
    test_rtos_libc_and_sprintf_parity()
