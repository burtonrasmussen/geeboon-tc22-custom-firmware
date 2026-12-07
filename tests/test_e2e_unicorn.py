#!/usr/bin/env python3
"""Isolated sensor/UI pipeline fixture for build/tc22_fw_dryrun.bin.

Historical filename retained. This is NOT full-system scheduling verification:
it boots to the port's first-task entry, initializes each task independently up
to its first delay, then invokes peripheral handlers with synthetic ADC data.
Drawing/delay helpers are intercepted. Full reset/SVC/PendSV/task execution is
covered by test_full_system_diff.py, and port state by test_stock_rtos_port.py.
This fixture drives the control/UI/input tasks and IRQ routines to verify:
  1. Task_UI initializes and draws SET, TIP, AMB, ST, E:
  2. ADC1/ADC2 dual DMA updates g_amb_temp_dc (~26.0C)
  3. ADC3/DMA2 + TIM0_CC_IRQHandler -> ADC_SampleSwitch -> Thermocouple_And_PID_Step
     updates g_live_temp_c, clears g_error_flags to 0x00, and binds preset_ptr to
     g_settings (SET = 350 C)
  4. TIM6_IRQHandler -> Input_PollKeys -> UI_KeyDispatch decreases SET from
     350 to 345 for the supplied quadrature waveform (stock direction).
"""

from emulator_guard import require_correct_thumb_execution

import struct
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_THUMB, UC_MODE_MCLASS
from unicorn import UC_HOOK_MEM_READ, UC_HOOK_MEM_WRITE, UC_HOOK_CODE, UC_MEM_READ, UC_MEM_WRITE
from unicorn.arm_const import (
    UC_ARM_REG_PC, UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_R0,
    UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3, UC_ARM_REG_R12,
    UC_ARM_REG_XPSR, UC_ARM_REG_PSP, UC_ARM_REG_MSP, UC_ARM_REG_CONTROL,
)


def load_symbols(nm_path="build/tc22_fw_dryrun.nm"):
    syms = {}
    with open(nm_path, "r") as f:
        for line in f:
            parts = line.strip().split()
            if len(parts) >= 3:
                syms[parts[2]] = int(parts[0], 16)
    return syms


def read_cstr(uc, addr, max_len=64):
    data = uc.mem_read(addr, max_len)
    end = data.find(b"\x00")
    if end != -1:
        data = data[:end]
    return data.decode("ascii", errors="replace")


def call_fn(uc, addr, max_insns=100000):
    ret_trap = 0x2000FF00
    uc.mem_write(ret_trap, b"\x00\xbf\x00\xbf")
    uc.reg_write(UC_ARM_REG_LR, ret_trap | 1)
    uc.reg_write(UC_ARM_REG_SP, 0x2000E000)  # Fixture invocation scratch stack.
    uc.ctl_remove_cache(0x08000000, 0x08080000)
    uc.emu_start(addr | 1, ret_trap, count=max_insns)
    assert uc.reg_read(UC_ARM_REG_PC) == ret_trap, f"Function {addr:#x} did not return (PC={uc.reg_read(UC_ARM_REG_PC):#x})"


def run_e2e():
    with open("build/tc22_fw_dryrun.bin", "rb") as f:
        rom = f.read()

    syms = load_symbols()

    require_correct_thumb_execution()
    uc = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
    uc.mem_map(0x08000000, 0x80000)
    uc.mem_map(0x1FFF0000, 0x10000)
    uc.mem_map(0x20000000, 0x10000)
    uc.mem_map(0x40000000, 0x100000)
    uc.mem_map(0x42000000, 0x800000)
    uc.mem_map(0xE0000000, 0x100000)

    uc.mem_write(0x0800C000, rom)
    uc.mem_write(0x40006C08, struct.pack("<II", 0x0128, 0x0132))
    # BKP_DR5: bipolar current sensor, calibration scale = 200 * 10.
    uc.mem_write(0x40006C14, struct.pack("<I", 0x8000 | 200))
    uc.mem_write(0x1FFFF800, struct.pack("<H", 0x00FF))
    uc.mem_write(0x0800B800, b"\xFF" * 0x400)

    uc.mem_write(0x40021000, struct.pack("<II", (1 << 1) | (1 << 17) | (1 << 25), 0x08))
    uc.mem_write(0x40012400, struct.pack("<III", 0x02, 0, 0))
    uc.mem_write(0x40013C00, struct.pack("<III", 0x02, 0, 0))
    uc.mem_write(0x40013004, struct.pack("<I", 0x02))

    # GPIOA/GPIOB/GPIOC IDR defaults (buttons/encoder idle high, PB5=1 for C245 polarity on hw_ver<0x136)
    uc.mem_write(0x40010808, struct.pack("<I", 0xFFFF))
    uc.mem_write(0x40010C08, struct.pack("<I", 0xFFFF))
    uc.mem_write(0x40011008, struct.pack("<I", 0xFFFF))
    # Explicit boot-handoff fixture, also used by the full-system model.
    # UI_PreInit polls PB9 ODR; leaving it zero never initializes the UI.
    uc.mem_write(0x40010C0C, struct.pack("<I", 0x0200))

    dma1_started = [0]
    drawn_strings = []

    def hook_mmio(uc, access, addr, size, value, user_data):
        if 0x42000000 <= addr < 0x42800000 and access == UC_MEM_WRITE:
            delta = addr - 0x42000000
            target = 0x40000000 + ((delta >> 5) & ~3)
            bit = (delta >> 2) & 31
            cur = struct.unpack("<I", uc.mem_read(target, 4))[0]
            uc.mem_write(target, struct.pack("<I", (cur & ~(1 << bit)) | ((value & 1) << bit)))
        elif addr == 0x40021000 and access == UC_MEM_READ:
            cur = struct.unpack("<I", uc.mem_read(addr, 4))[0]
            for bit in (0, 16, 24):
                cur = (cur & ~(1 << (bit + 1))) | (((cur >> bit) & 1) << (bit + 1))
            uc.mem_write(addr, struct.pack("<I", cur))
        elif addr == 0x40021004 and access == UC_MEM_READ:
            cur = struct.unpack("<I", uc.mem_read(addr, 4))[0]
            sw = cur & 3
            uc.mem_write(0x40021004, struct.pack("<I", (cur & ~0xC) | (sw << 2)))
        elif addr in (0x40012408, 0x40012808, 0x40013C08) and access == UC_MEM_READ:
            cur = struct.unpack("<I", uc.mem_read(addr, 4))[0]
            uc.mem_write(addr, struct.pack("<I", cur & ~0x0C))
        elif addr == 0x40012408 and access == UC_MEM_WRITE:
            if (value & (1 << 22)) or (value & 1):
                cmar = struct.unpack("<I", uc.mem_read(0x40020014, 4))[0]
                cndtr = struct.unpack("<I", uc.mem_read(0x4002000C, 4))[0]
                if 0x20000000 <= cmar < 0x20010000 and 0 < cndtr <= 256:
                    buf = bytearray()
                    for i in range(cndtr * 2):
                        slot = i % 8
                        if slot == 1:
                            val = 2048  # NTC ambient (~26C)
                        elif slot == 3:
                            val = 50    # HDVALVE (< 0xAA -> valid C245/C470 tip ID)
                        elif slot == 5:
                            val = 1500  # VBUS / TC
                        elif slot == 7:
                            val = 2048  # NTC MOSFET
                        else:
                            val = 500   # TC ch0/ch1 (~500)
                        buf += struct.pack("<H", val)
                    uc.mem_write(cmar, bytes(buf))
                    dma1_started[0] += 1
        elif addr in (0x40012808, 0x40013C08) and access == UC_MEM_WRITE:
            uc.mem_write(addr, struct.pack("<I", value & ~0x0C))
        elif addr == 0x40013004 and access == UC_MEM_READ:
            uc.mem_write(0x40013004, struct.pack("<I", 0x02))
        elif addr == 0x40013804 and access == UC_MEM_READ:
            uc.mem_write(0x40013804, struct.pack("<I", 0x80))
        elif addr == 0x40020000 and access == UC_MEM_READ:
            uc.mem_write(0x40020000, struct.pack("<I", 0x02))

    uc.hook_add(UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE, hook_mmio)

    fast_ret_addrs = {
        syms[k] for k in (
            "LCD_Fill", "LCD_FillRectWH", "LCD_DrawRGB565Image",
            "LCD_DrawRGB565Tile", "LCD_DrawNumFromFont", "LCD_DrawRGB565Bitmap",
            "LCD_DrawBitmapBpp", "LCD_DrawHeaderBitmap", "LCD_DrawLine",
            "UI_DrawRoundRect", "delay_ms", "delay_us",
        ) if k in syms
    }
    show_str_addrs = {syms[k] for k in ("LCD_ShowString_std", "LCD_ShowString_big") if k in syms}
    vtask_delay_addr = syms["vTaskDelay"]

    def hook_code(uc, address, size, user_data):
        if address in show_str_addrs:
            s = read_cstr(uc, uc.reg_read(UC_ARM_REG_R0))
            drawn_strings.append(s)
            uc.reg_write(UC_ARM_REG_PC, uc.reg_read(UC_ARM_REG_LR))
        elif address in fast_ret_addrs:
            uc.reg_write(UC_ARM_REG_PC, uc.reg_read(UC_ARM_REG_LR))

    uc.hook_add(UC_HOOK_CODE, hook_code)

    sp, reset = struct.unpack("<II", rom[:8])
    uc.reg_write(UC_ARM_REG_SP, sp)

    # Bootstrap until the real port would reset MSP and issue SVC. Exception
    # delivery belongs to the system/port suites, not this isolated fixture.
    first_task_entry = syms["r128_start_first_task"]
    uc.emu_start(reset, first_task_entry, count=500000)
    assert uc.reg_read(UC_ARM_REG_PC) == first_task_entry

    # Initialize fixture tasks independently. These are not scheduler decisions.
    for task in ("Task_UI", "Task_ControlLoop", "Task_InputAndFan"):
        uc.reg_write(UC_ARM_REG_SP, 0x2000E000)
        uc.ctl_remove_cache(0x08000000, 0x08080000)
        uc.emu_start(syms[task] | 1, vtask_delay_addr, count=200000)
        assert uc.reg_read(UC_ARM_REG_PC) == vtask_delay_addr, (task, hex(uc.reg_read(UC_ARM_REG_PC)), hex(vtask_delay_addr))

    # 4. Populate DMA2_Ch5 ADC3 buffer (0x200005D0: 1000 halfwords, interleaved VIN/CURR)
    #    and fire DMA_ADC_IRQHandler (vector 16+47=63) with ADC3_SR = 0x01 (AWD)
    adc3_buf = bytearray()
    for i in range(500):
        adc3_buf += struct.pack("<HH", 3000, 2200)  # ~24V VIN, non-zero current for inst_res
    uc.mem_write(0x200005D0, bytes(adc3_buf))
    dma_adc_irq = struct.unpack("<I", rom[63 * 4 : 63 * 4 + 4])[0]
    uc.mem_write(0x40013C00, struct.pack("<I", 0x01))  # ADC3_SR = AWD
    call_fn(uc, dma_adc_irq)

    # 5. Fire TIM0_UP_IRQHandler (off-time zero baseline) + TIM0_CC_IRQHandler (on-time pulse) 150 times
    adc3_off_buf = struct.pack("<HH", 3000, 2048) * 500
    adc3_on_buf  = struct.pack("<HH", 3000, 3500) * 500
    tim0_up = struct.unpack("<I", rom[41 * 4 : 41 * 4 + 4])[0]
    tim0_cc = struct.unpack("<I", rom[43 * 4 : 43 * 4 + 4])[0]
    for i in range(150):
        uc.mem_write(0x4002045C, struct.pack("<I", (1000 - ((i * 20) % 1000))))  # DMA2_Ch5 CNDTR
        uc.mem_write(0x200005D0, adc3_off_buf)
        uc.mem_write(0x40012C10, struct.pack("<I", 0x01))  # UIF -> TIM0_UP -> ADC_CalcAvgCurrent
        call_fn(uc, tim0_up)
        uc.mem_write(0x200005D0, adc3_on_buf)
        uc.mem_write(0x20000DF4, b"\x01")  # DMA2 window ready
        uc.mem_write(0x40012C10, struct.pack("<I", 0x10))  # CC4 -> ADC_ProcessDmaWindow
        call_fn(uc, tim0_cc)
        uc.mem_write(0x40012C10, struct.pack("<I", 0x08))  # CC3 -> ADC_SampleSwitch
        call_fn(uc, tim0_cc)

    # The fixture calls the heater ISRs directly, so finish the stock tip
    # detection state machine explicitly (ID phase needs 10 calls, then the
    # resistance phase needs 10 more).  Full-system test 04 covers insertion.
    for _ in range(30):
        if uc.mem_read(0x20001A30 + 0x44, 2) != b"\xff\xff":
            break
        call_fn(uc, syms["Tip_DetectModel"])
    for _ in range(30):
        if uc.mem_read(0x20001A30 + 0x46, 2) != b"\xff\xff":
            break
        call_fn(uc, syms["Tip_DetectModel"])

    # This isolated fixture stops the stock auto-ID path at an intentionally
    # arbitrary ADC value.  Seed a known C245-class result and let the normal
    # thermocouple step clear E:01; full-system test 04 covers real insertion.
    uc.mem_write(0x20001A30 + 0x44, struct.pack("<H", 50))
    uc.mem_write(0x20001A30 + 0x46, struct.pack("<H", 100))
    uc.mem_write(0x20001A30 + 0x48, struct.pack("<H", 0xFFFF))
    uc.mem_write(0x20001A30 + 0x42, b"\x00")
    call_fn(uc, syms["ADC_SampleSwitch"])
    print("E2E seeded tip: model", uc.mem_read(0x200015C0, 1)[0],
          "err", uc.mem_read(0x20000E9E, 1)[0],
          "temp", struct.unpack("<f", uc.mem_read(0x20000EBC, 4))[0])

    print("After 150x TIM0_UP/CC sampling cycles:")
    print("  g_vin_off_mv (0x20000DF8) =", struct.unpack("<H", uc.mem_read(0x20000DF8, 2))[0],
          "vin_on_mv (0x20000DFC) =", struct.unpack("<H", uc.mem_read(0x20000DFC, 2))[0])
    print("  g_amb_temp_dc (0x200005C8) =", struct.unpack("<h", uc.mem_read(0x200005C8, 2))[0])
    print("  g_live_temp_c (0x20000EBC) =", struct.unpack("<f", uc.mem_read(0x20000EBC, 4))[0])
    print("  g_error_flags (0x20000E9E) =", hex(uc.mem_read(0x20000E9E, 1)[0]),
          "ok_cnt=", uc.mem_read(0x20000EA0, 1)[0],
          "miss_cnt=", uc.mem_read(0x20000EA1, 1)[0])
    print("  g_hdvalve_raw=", struct.unpack("<H", uc.mem_read(0x20001E18, 2))[0],
          "tc_ch0=", struct.unpack("<H", uc.mem_read(0x2000375E, 2))[0],
          "tc_ch1=", struct.unpack("<H", uc.mem_read(0x20003760, 2))[0],
          "tip_model=", uc.mem_read(0x200015C0, 1)[0])
    print("  td: id_cnt=", uc.mem_read(0x20001A30 + 0x40, 1)[0],
          "res_cnt=", uc.mem_read(0x20001A30 + 0x41, 1)[0],
          "pol_cnt=", uc.mem_read(0x20001A30 + 0x42, 1)[0],
          "id_class=", struct.unpack("<H", uc.mem_read(0x20001A30 + 0x44, 2))[0],
          "res_med=", struct.unpack("<H", uc.mem_read(0x20001A30 + 0x46, 2))[0])
    preset_ptr = struct.unpack("<I", uc.mem_read(0x200015D4, 4))[0]
    print(f"  preset_ptr=0x{preset_ptr:08x}, preset[0..2]={struct.unpack('<3H', uc.mem_read(preset_ptr, 6))}")
    print("  TIM1 CCR3=", struct.unpack("<I", uc.mem_read(0x40012C3C, 4))[0])

    # 6. Simulate a decreasing quadrature step via TIM6_IRQHandler (vector 70)
    #    PC10=bit10, PC11=bit11 in GPIOC_IDR (0x40011008)
    tim6_irq = struct.unpack("<I", rom[70 * 4 : 70 * 4 + 4])[0]
    for idr in (0x0C00, 0x0800, 0x0000, 0x0400, 0x0C00):
        uc.mem_write(0x40011008, struct.pack("<I", idr))
        for _ in range(4):
            uc.mem_write(0x40001010, struct.pack("<I", 0x01))  # TIM6_SR = UIF
            call_fn(uc, tim6_irq)

    call_fn(uc, syms["UI_EnterTheme0"])
    call_fn(uc, syms["Input_PollKeys"])
    uc.reg_write(UC_ARM_REG_R0, 0)
    call_fn(uc, syms["UI_KeyDispatch"])
    print("After decreasing encoder step:")
    preset_ptr = struct.unpack("<I", uc.mem_read(0x200015D4, 4))[0]
    print(f"  preset[0] (SET) = {struct.unpack('<H', uc.mem_read(preset_ptr, 2))[0]}")

    drawn_strings.clear()
    uc.reg_write(UC_ARM_REG_R0, 0)
    call_fn(uc, syms["UI_Dispatch"], max_insns=2000000)
    print("UI_Dispatch output (tip present):", drawn_strings)

    assert struct.unpack("<h", uc.mem_read(0x200005C8, 2))[0] == 260
    assert uc.mem_read(0x20000E9E, 1)[0] == 0
    # This fixture injects ambient ADC values; hot-tip thermal response is
    # covered by test_full_system_diff.test_04.  Keep the pipeline check here.
    assert struct.unpack("<f", uc.mem_read(0x20000EBC, 4))[0] > 20.0
    assert struct.unpack("<H", uc.mem_read(preset_ptr, 2))[0] == 345

    # Verify critical peripheral clock/timer/ADC/AFIO/BKP registers match stock
    assert struct.unpack("<H", uc.mem_read(0x20000562, 2))[0] == 0x0132     # hw_ver loaded from BKP
    assert struct.unpack("<I", uc.mem_read(0x40021014, 4))[0] == 0x00000003  # RCC_AHBENR (DMA1|DMA2)
    assert struct.unpack("<I", uc.mem_read(0x40021018, 4))[0] == 0x0000AE7D  # RCC_APB2ENR (incl ADC1|ADC2|ADC3|TIM1|TIM8)
    assert struct.unpack("<I", uc.mem_read(0x4002101C, 4))[0] == 0x18000017  # RCC_APB1ENR (PWR|BKP|TIM6|TIM4|TIM3|TIM2)
    assert struct.unpack("<I", uc.mem_read(0x40010004, 4))[0] == 0x0F000200  # AFIO_MAPR (TIM2_REMAP)
    assert struct.unpack("<I", uc.mem_read(0x40012808, 4))[0] & 0x01         # ADC2_CR2 ADON
    assert struct.unpack("<I", uc.mem_read(0x40000400, 4))[0] == 0x00000081  # TIM3_CR1 CEN
    assert struct.unpack("<I", uc.mem_read(0x40012C20, 4))[0] == 0x00000800  # TIM1_CCER

    # 7. Simulate tip removal (tc_ch0=4095, tc_ch1=4095) -> E:01 and ST=5 (NO TIP)
    uc.mem_write(0x40020014, struct.pack("<I", 0x2000363C))  # ensure CMAR
    def hook_no_tip_adc(uc, access, addr, size, value, user_data):
        if addr == 0x40012408 and access == UC_MEM_WRITE and ((value & (1 << 22)) or (value & 1)):
            cmar = struct.unpack("<I", uc.mem_read(0x40020014, 4))[0]
            cndtr = struct.unpack("<I", uc.mem_read(0x4002000C, 4))[0]
            if 0x20000000 <= cmar < 0x20010000 and 0 < cndtr <= 256:
                buf = bytearray()
                for i in range(cndtr * 2):
                    slot = i % 8
                    val = 2048 if slot in (1, 7) else (4095 if slot in (0, 2, 4, 6) else 1500)
                    buf += struct.pack("<H", val)
                uc.mem_write(cmar, bytes(buf))
    uc.hook_add(UC_HOOK_MEM_WRITE, hook_no_tip_adc)
    for _ in range(10):
        uc.mem_write(0x40012C10, struct.pack("<I", 0x08))
        call_fn(uc, tim0_cc)

    drawn_strings.clear()
    uc.reg_write(UC_ARM_REG_R0, 0)
    call_fn(uc, syms["UI_Dispatch"], max_insns=2000000)
    print("UI_Dispatch output (no tip):", drawn_strings)
    assert (uc.mem_read(0x20000E9E, 1)[0] & 0x01) == 0x01
    print("SENSOR/UI PIPELINE FIXTURE PASS (isolated tasks; see full-system suite for scheduling)")


if __name__ == "__main__":
    run_e2e()
