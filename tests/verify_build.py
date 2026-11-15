#!/usr/bin/env python3
"""Verify both linked images before any staged hardware testing."""

from pathlib import Path
import struct
import subprocess

ROOT = Path(__file__).resolve().parents[1]
import os
_TOOLCHAIN = Path(os.environ.get(
    "TC22_TOOLCHAIN",
    str(ROOT / "tools" / "toolchain" / "gcc-arm-none-eabi-9-2019-q4-major" / "bin"),
))
NM = _TOOLCHAIN / "arm-none-eabi-nm"
APP_BASE = 0x0800C000
STYLE_BASE = 0x08040900
STYLE_BYTES = 0x100
BG_BASE = 0x08040A00
BG_BYTES = 153600
IMAGE_BYTES = 369152
STOCK_BIN = ROOT / "firmware/stock/TC24_TC22_1.28_20260509.bin"
VECTORS = {
    1: "Reset_Handler", 3: "HardFault_Handler", 11: "SVC_Handler", 14: "PendSV_Handler",
    15: "SysTick_Handler", 36: "USB_LP_CAN1_RX0_IRQHandler", 41: "TIM0_UP_IRQHandler",
    43: "TIM0_CC_IRQHandler", 63: "DMA_ADC_IRQHandler", 70: "TIM6_IRQHandler",
}


def verify(stem):
    elf = ROOT / "build" / f"{stem}.elf"
    image = (ROOT / "build" / f"{stem}.bin").read_bytes()
    symbols = {}
    for line in subprocess.check_output([str(NM), "-n", str(elf)], text=True).splitlines():
        parts = line.split()
        if len(parts) == 3:
            symbols[parts[2]] = int(parts[0], 16)
    assert not subprocess.check_output([str(NM), "-u", str(elf)], text=True).strip(), "Unresolved symbols"
    assert symbols["g_isr_vector"] == APP_BASE
    assert len(image) == IMAGE_BYTES, f"Image length {len(image)} != {IMAGE_BYTES}"
    assert symbols["_etext"] <= STYLE_BASE, "Reconstructed code overlaps style assets"
    sp = struct.unpack_from("<I", image)[0]
    assert sp == symbols["_estack"] and sp % 8 == 0
    assert sp == 0x20003F08, "Initial MSP differs from stock"
    assert 0x20003B80 <= symbols["_sdata"] <= symbols["_edata"] <= symbols["_sbss"]
    assert symbols["_sbss"] <= symbols["_ebss"] < sp <= 0x20010000
    for index, name in VECTORS.items():
        target = struct.unpack_from("<I", image, index * 4)[0]
        assert target == (symbols[name] | 1), (index, name, hex(target))
        assert target != (symbols["Default_Handler"] | 1), name
        assert APP_BASE <= (target & ~1) < symbols["_etext"], name
    assert "Data_InitNamedSram" in symbols, "Named SRAM initializer missing"
    for obsolete in ("r128_scatter_compressed_start", "r128_scatter_zero_record"):
        assert obsolete not in symbols, f"Obsolete raw scatter asset still linked: {obsolete}"
    stock = STOCK_BIN.read_bytes()
    rom_assets = image[0x0800C130 - APP_BASE:0x08028B68 - APP_BASE]
    assert rom_assets == stock[0x0800C130 - APP_BASE:0x08028B68 - APP_BASE], "ROM assets partition mismatch"
    for sym_name in ("g_asset_tool_c470", "g_gbk16_table", "g_font_tables", "g_font_digits_67x90", "g_asset_pwr_grad", "g_stock_style_colors", "g_stock_bg_image"):
        assert sym_name in symbols, f"Missing named asset symbol: {sym_name}"
    style = image[STYLE_BASE - APP_BASE:STYLE_BASE - APP_BASE + STYLE_BYTES]
    background = image[BG_BASE - APP_BASE:BG_BASE - APP_BASE + BG_BYTES]
    assert style == stock[STYLE_BASE - APP_BASE:STYLE_BASE - APP_BASE + STYLE_BYTES], "Style partition mismatch"
    assert background == stock[BG_BASE - APP_BASE:BG_BASE - APP_BASE + BG_BYTES], "Background image mismatch"
    print(f"{stem}: {len(image):,} bytes, end={APP_BASE + len(image):#010x}, "
          f"SP={sp:#010x}; vectors, RAM layout, linkage, scatter and trailing-asset audit PASS")
    assert symbols["SVC_Handler"] == symbols["r128_svc"]
    assert symbols["PendSV_Handler"] == symbols["r128_pendsv"]
    assert symbols["SysTick_Handler"] == symbols["r128_systick_vector"]
    assert symbols["FreeRTOS_StartScheduler"] == symbols["r128_start_scheduler"]
    assert symbols["HardFault_Handler"] == symbols["r128_hardfault"]
    assert symbols["SystemInit"] == symbols["r128_system_init"]
    assert symbols["Reset_Handler"] == symbols["r128_reset_entry"]
    assert symbols["TIM0_UP_IRQHandler"] == symbols["r128_heater_update_irq"]
    assert symbols["TIM0_CC_IRQHandler"] == symbols["r128_heater_compare_irq"]
    assert symbols["Clock_Init"] == symbols["r128_clock_init"]
    assert symbols["PID_ResetIntegrator"] == symbols["r128_select_preset"]
    assert "g_default_preset" not in symbols, "Invented preset defaults remain linked"
    assert "RTOS_SelectNextTask" not in symbols, "Custom scheduler is still linked"
    print("  Recovered stock kernel/port linked; SVC, PendSV and SysTick aliases verified.")


if __name__ == "__main__":
    verify("tc22_fw")
    verify("tc22_fw_dryrun")
