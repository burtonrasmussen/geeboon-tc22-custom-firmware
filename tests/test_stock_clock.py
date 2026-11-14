#!/usr/bin/env python3
"""Compare stock clock instructions with recovered C, including MMIO order.

The whole-path fixture models only RCC ready/status and peripheral bit-band.
It does not establish oscillator lock time or physical flash wait-state safety.
"""
import random
import struct
import unittest
from unicorn import UC_HOOK_MEM_READ, UC_HOOK_MEM_WRITE
from unicorn.arm_const import UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_PC
from test_differential import init_uc_with_stock, compile_c_for_uc, C_CODE_BASE, SENTINEL_LR

STOCK = {
    "rcc_deinit": 0x08030484, "rcc_hse_config": 0x080304bc,
    "rcc_hsi_cmd": 0x080304f0, "rcc_pll_config": 0x080304f6,
    "rcc_pll_cmd": 0x08030506, "rcc_sysclk_config": 0x0803050c,
    "rcc_sysclk_source": 0x0803051a, "rcc_hclk_config": 0x08030524,
    "rcc_pclk1_config": 0x08030532, "rcc_pclk2_config": 0x08030540,
    "get_clocks": 0x0803057a, "rcc_flag": 0x0803065c,
    "flash_latency": 0x08032eac, "flash_prefetch": 0x08032ebc,
    "clock_pll_setup": 0x08036aa0, "clock_init": 0x08036b08,
}


class StockClock(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.code, cls.symbols = compile_c_for_uc(["reconstruction/clock128.c"])

    def setUp(self):
        self.vms = [init_uc_with_stock(mclass=True), init_uc_with_stock(mclass=True)]
        self.vms[1].mem_write(C_CODE_BASE, self.code)
        self.writes = [[], []]
        self.reads = [[], []]
        self.model_ready = False
        self.ready_delay = 0
        self.polls = [{}, {}]
        for index, vm in enumerate(self.vms):
            vm.mem_map(0x42000000, 0x800000)
            def write(uc, access, address, size, value, i):
                if address >= 0x40000000:
                    self.writes[i].append((address, size, value))
                if address in (0x42420000, 0x42420060):
                    bit = (address - 0x42420000) // 4
                    old = struct.unpack("<I", uc.mem_read(0x40021000, 4))[0]
                    uc.mem_write(0x40021000, struct.pack("<I", (old & ~(1 << bit)) | ((value & 1) << bit)))
                    self.polls[i][bit] = 0
            def read(uc, access, address, size, value, i):
                if self.model_ready and address == 0x40021000:
                    word = struct.unpack("<I", uc.mem_read(address, 4))[0]
                    for bit in (0, 24):
                        if word & (1 << bit):
                            self.polls[i][bit] = self.polls[i].get(bit, 0) + 1
                            if self.polls[i][bit] > self.ready_delay:
                                word |= 1 << (bit + 1)
                            else:
                                word &= ~(1 << (bit + 1))
                    uc.mem_write(address, struct.pack("<I", word))
                if self.model_ready and address == 0x40021004:
                    word = struct.unpack("<I", uc.mem_read(address, 4))[0]
                    word = (word & ~12) | ((word & 3) << 2)
                    uc.mem_write(address, struct.pack("<I", word))
                if address >= 0x40000000:
                    self.reads[i].append((address, size, bytes(uc.mem_read(address, size))))
            vm.hook_add(UC_HOOK_MEM_WRITE, write, index)
            vm.hook_add(UC_HOOK_MEM_READ, read, index)

    def word(self, address, value):
        for vm in self.vms:
            vm.mem_write(address, struct.pack("<I", value))

    def call(self, name, *args, returns=False):
        results = []
        for i, vm in enumerate(self.vms):
            self.writes[i].clear()
            self.reads[i].clear()
            for reg, arg in zip((UC_ARM_REG_R0, UC_ARM_REG_R1), args):
                vm.reg_write(reg, arg)
            vm.reg_write(UC_ARM_REG_SP, 0x2000f000)
            vm.reg_write(UC_ARM_REG_LR, SENTINEL_LR)
            address = STOCK[name] if i == 0 else self.symbols["r128_" + name]
            vm.emu_start(address | 1, SENTINEL_LR & ~1, timeout=1000000, count=10000)
            self.assertEqual(vm.reg_read(UC_ARM_REG_PC), SENTINEL_LR & ~1, name)
            results.append(vm.reg_read(UC_ARM_REG_R0))
        if returns:
            self.assertEqual(*results, name)
        self.assertEqual(*self.writes, name + " MMIO write order/value")
        self.assertEqual(*self.reads, name + " MMIO read order/value")
        self.assertEqual(bytes(self.vms[0].mem_read(0x20000000, 0xe000)),
                         bytes(self.vms[1].mem_read(0x20000000, 0xe000)), name + " SRAM")

    def test_register_helpers(self):
        rng = random.Random(0x30484)
        for seed in [0, 0xffffffff] + [rng.getrandbits(32) for _ in range(30)]:
            for address in (0x40021000, 0x40021004, 0x40021020, 0x40021024, 0x40022000):
                self.word(address, seed)
            for name, args in [
                ("rcc_deinit", ()), ("rcc_hse_config", (0,)),
                ("rcc_hse_config", (0x10000,)), ("rcc_hse_config", (0x40000,)),
                ("rcc_hse_config", (0xffffffff,)),
                ("rcc_hsi_cmd", (1,)), ("rcc_pll_cmd", (0,)),
                ("rcc_pll_config", (0x30000, 0x8340000)),
                ("rcc_sysclk_config", (2,)), ("rcc_hclk_config", (0xb0,)),
                ("rcc_pclk1_config", (0x400,)), ("rcc_pclk2_config", (0x600,)),
                ("flash_latency", (2,)), ("flash_prefetch", (0x10,)),
            ]:
                self.call(name, *args)
            self.call("rcc_sysclk_source", returns=True)
            for flag in range(128):
                self.call("rcc_flag", flag, returns=True)

    def test_frequency_tree(self):
        rng = random.Random(0x3057a)
        # All source/multiplier/extension combinations, plus prescaler mixtures.
        cfgrs = [8 | (mul << 18) | (source << 16) | (ext << 27)
                 for mul in range(16) for source in range(4) for ext in range(2)]
        cfgrs += [rng.getrandbits(32) for _ in range(500)]
        for cfgr in cfgrs:
            self.word(0x40021004, cfgr)
            self.call("get_clocks", 0x20005000)

    def test_complete_clock_setup(self):
        for delay in (0, 1, 5):
            for seed in (0, 0xffffffff, 0x08550000):
                self.model_ready = True
                self.ready_delay = delay
                self.polls = [{}, {}]
                for address in (0x40021000, 0x40021004, 0x40021018, 0x40022000):
                    self.word(address, seed)
                self.call("clock_init")
                self.assertIn((0xe000e014, 4, 119999), self.writes[0])
                self.assertEqual(self.writes[0][-1], (0xe000ed23, 1, 0x40))


if __name__ == "__main__":
    unittest.main(verbosity=2)
