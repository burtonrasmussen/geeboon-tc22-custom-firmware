#!/usr/bin/env python3
"""Run both application resets on dirty SRAM and audit the pre-main result.

Pointer-scrubbed data remains an explicit difference from stock. This verifies
the linked startup's ranges and untouched bytes, not complete data relocation.
"""
from pathlib import Path
import struct
import unittest
from unicorn.arm_const import UC_ARM_REG_SP, UC_ARM_REG_PC
from test_differential import init_uc_with_stock
from test_full_system_diff import load_nm_symbols
from test_data_relocations import assert_initialized_data

ROOT = Path(__file__).resolve().parents[1]


class ResetImages(unittest.TestCase):
    def test_normal_and_dryrun_reset_dirty_ram(self):
        for stem in ("tc22_fw", "tc22_fw_dryrun"):
            image = (ROOT / "build" / (stem + ".bin")).read_bytes()
            symbols = load_nm_symbols(ROOT / "build" / (stem + ".nm"))
            for pattern in (0, 0xa5, 0xff):
                with self.subTest(stem=stem, pattern=pattern):
                    vm = init_uc_with_stock(mclass=True)
                    vm.mem_write(0x0800c000, image)
                    vm.mem_write(0x20000000, bytes([pattern]) * 0x10000)
                    vm.ctl_remove_cache(0x08000000, 0x08100000)
                    sp, reset = struct.unpack_from("<2I", image)
                    vm.reg_write(UC_ARM_REG_SP, sp)
                    vm.emu_start(reset, symbols["main"], count=200000)
                    self.assertEqual(vm.reg_read(UC_ARM_REG_PC), symbols["main"])
                    normalized = assert_initialized_data(self, vm, symbols)
                    expected = (normalized + bytes([pattern]) * 2 +
                                bytes(0x1ce4) + bytes([pattern]) * (0x3b80 - 0x3b08))
                    actual = bytearray(vm.mem_read(0x20000000, 0x3b80))
                    actual[:len(normalized)] = normalized
                    self.assertEqual(bytes(actual), expected)
                    data_bytes = symbols["_edata"] - symbols["_sdata"]
                    if data_bytes:
                        offset = symbols["_sidata"] - 0x0800c000
                        self.assertEqual(bytes(vm.mem_read(symbols["_sdata"], data_bytes)),
                                         image[offset:offset + data_bytes])
                    bss_bytes = symbols["_ebss"] - symbols["_sbss"]
                    self.assertEqual(bytes(vm.mem_read(symbols["_sbss"], bss_bytes)), bytes(bss_bytes))


if __name__ == "__main__":
    unittest.main(verbosity=2)
