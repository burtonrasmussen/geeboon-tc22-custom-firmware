#!/usr/bin/env python3
"""Verify RCC reset write order and HardFault reset request against stock."""
import random
import struct
import unittest
from unicorn import UC_HOOK_MEM_WRITE
from unicorn.arm_const import UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_PC
from test_differential import init_uc_with_stock, compile_c_for_uc, C_CODE_BASE, SENTINEL_LR


class StockStartup(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.code, cls.symbols = compile_c_for_uc(["reconstruction/startup128.c"])

    def setUp(self):
        self.vms = [init_uc_with_stock(mclass=True), init_uc_with_stock(mclass=True)]
        self.vms[1].mem_write(C_CODE_BASE, self.code)
        self.writes = [[], []]
        for i, vm in enumerate(self.vms):
            def record(uc, access, address, size, value, index):
                if address >= 0x40000000:
                    self.writes[index].append((address, size, value))
            vm.hook_add(UC_HOOK_MEM_WRITE, record, i)

    def word(self, address, value):
        for vm in self.vms:
            vm.mem_write(address, struct.pack("<I", value))

    def run_pair(self, stock, symbol, returns=True):
        for i, (vm, address) in enumerate(zip(self.vms, (stock, self.symbols[symbol]))):
            self.writes[i].clear()
            before = bytes(vm.mem_read(0x20000000, 0xe000))
            vm.reg_write(UC_ARM_REG_SP, 0x2000f000)
            vm.reg_write(UC_ARM_REG_LR, SENTINEL_LR)
            vm.ctl_remove_cache(0x08000000, 0x08100000)
            vm.emu_start(address | 1, SENTINEL_LR & ~1, timeout=1000000, count=100)
            self.assertEqual(bytes(vm.mem_read(0x20000000, 0xe000)), before)
            if returns:
                self.assertEqual(vm.reg_read(UC_ARM_REG_PC), SENTINEL_LR & ~1)
            else:
                self.assertNotEqual(vm.reg_read(UC_ARM_REG_PC), SENTINEL_LR & ~1)
        self.assertEqual(self.writes[0], self.writes[1])

    def test_system_init_order_and_masks(self):
        rng = random.Random(0x37988)
        for cr, cfgr in [(0, 0), (0xffffffff, 0xffffffff)] + [
                (rng.getrandbits(32), rng.getrandbits(32)) for _ in range(200)]:
            self.word(0x40021000, cr)
            self.word(0x40021004, cfgr)
            self.word(0xe000ed08, 0x0800c000)
            self.run_pair(0x08037988, "r128_system_init")
            self.assertEqual(self.writes[0], [
                (0x40021000, 4, cr | 1),
                (0x40021004, 4, cfgr & 0xf8ff0000),
                (0x40021000, 4, (cr | 1) & 0xfef6ffff),
                (0x40021000, 4, (cr | 1) & 0xfef2ffff),
                (0x40021004, 4, cfgr & 0xf8800000),
                (0x40021008, 4, 0x009f0000),
                (0xe000ed08, 4, 0x08000000)])

    def test_hardfault_requests_reset_preserving_priority_group(self):
        for group in range(8):
            self.word(0xe000ed0c, 0xfffff8ff | (group << 8))
            self.run_pair(0x080379da, "r128_hardfault", returns=False)
            self.assertEqual(self.writes[0], [(0xe000ed0c, 4, 0x05fa0004 | (group << 8))])


if __name__ == "__main__":
    unittest.main(verbosity=2)
