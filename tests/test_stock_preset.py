#!/usr/bin/env python3
"""Stock preset selection must not synthesize or repair calibration/defaults."""
import random
import struct
import unittest
from unicorn.arm_const import UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_PC
from test_differential import init_uc_with_stock, compile_c_for_uc, C_CODE_BASE, SENTINEL_LR


class StockPreset(unittest.TestCase):
    def test_all_saved_models_and_valid_invalid_current_models(self):
        code, symbols = compile_c_for_uc(["reconstruction/preset128.c"])
        vms = [init_uc_with_stock(mclass=True), init_uc_with_stock(mclass=True)]
        vms[1].mem_write(C_CODE_BASE, code)
        rng = random.Random(0x2efe4)
        fixture = rng.randbytes(0x1e24)
        for saved in range(256):
            for current in (*range(8), 127, 128, 254, 255):
                for i, vm in enumerate(vms):
                    vm.mem_write(0x20000000, fixture)
                    vm.mem_write(0x200015c0, bytes([current]))
                    vm.mem_write(0x2000055c, bytes([saved]))
                    vm.reg_write(UC_ARM_REG_SP, 0x2000f000)
                    vm.reg_write(UC_ARM_REG_LR, SENTINEL_LR)
                    address = 0x0802efe4 if i == 0 else symbols["r128_select_preset"]
                    vm.emu_start(address | 1, SENTINEL_LR & ~1, count=200)
                    self.assertEqual(vm.reg_read(UC_ARM_REG_PC), SENTINEL_LR & ~1)
                self.assertEqual(bytes(vms[0].mem_read(0x20000000, 0xe000)),
                                 bytes(vms[1].mem_read(0x20000000, 0xe000)), (saved, current))
                # Original fallback storage remains byte-identical, even if
                # its values look unsuitable; selection is not validation.
                self.assertEqual(bytes(vms[1].mem_read(0x200015e8, 56)), fixture[0x15e8:0x1620])


if __name__ == "__main__":
    unittest.main(verbosity=2)
