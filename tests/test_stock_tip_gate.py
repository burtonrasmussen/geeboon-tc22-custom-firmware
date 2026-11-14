#!/usr/bin/env python3
"""Stock decision block: disconnect thresholds, debounce and exact field writes.

The three dependency bodies are isolated in both VMs; their call order is checked.
Full SRAM excluding the invocation scratch stack must agree.
"""
import itertools
import random
import struct
import unittest
from unicorn import UC_HOOK_CODE
from unicorn.arm_const import UC_ARM_REG_PC, UC_ARM_REG_LR, UC_ARM_REG_SP, UC_ARM_REG_R0
from test_differential import init_uc_with_stock, compile_c_for_uc, call_thumb, C_CODE_BASE, SENTINEL_LR

HELPERS = {"PID_ResetIntegrator": 0x0802efe4,
           "PB15_AuxOn": 0x0802f566, "Tool_DetectInit": 0x0802f5a0}


class StockTipGate(unittest.TestCase):
    def test_thresholds_debounce_wrap_and_preserved_override(self):
        code, symbols = compile_c_for_uc(["reconstruction/tip_gate128.c"],
            "\n".join("void " + name + "(void) {}" for name in HELPERS))
        vms = [init_uc_with_stock(mclass=True), init_uc_with_stock(mclass=True)]
        vms[1].mem_write(C_CODE_BASE, code)
        calls = [[], []]
        for index, vm in enumerate(vms):
            for name, stock in HELPERS.items():
                address = stock if index == 0 else symbols[name]
                def helper(uc, address, size, ctx):
                    index, name = ctx
                    calls[index].append(name)
                    uc.reg_write(UC_ARM_REG_PC, uc.reg_read(UC_ARM_REG_LR))
                vm.hook_add(UC_HOOK_CODE, helper, (index, name), begin=address, end=address)
        def stop(uc, address, size, _): uc.emu_stop()
        for address in (0x0802ae9a, 0x0802b076):
            vms[0].hook_add(UC_HOOK_CODE, stop, begin=address, end=address)
        for vm in vms: vm.ctl_remove_cache(0x08000000, 0x08100000)
        seed = bytes(vms[0].mem_read(0x20000000, 0xe000))
        edges = (0, 19, 20, 4079, 4080, 4089, 4090, 4095)
        fixtures = [(model, hw, a, b, 3, 2, 60, 0xaf)
                    for model, hw, a, b in itertools.product(range(8), (0, 309, 310, 65535), edges, edges)]
        rng = random.Random(0x2adbe)
        fixtures += [(rng.randrange(8), rng.choice((309, 310)), rng.choice(edges), rng.choice(edges),
                      rng.choice((0, 1, 2, 254, 255)), rng.choice((0, 1, 2, 255)),
                      rng.choice((0, 1, 2, 60, 254, 255, 256, 65535)), rng.randrange(256))
                     for _ in range(1000)]
        for fixture in fixtures:
            model, hw, a, b, good, bad, frequency, errors = fixture
            for index, vm in enumerate(vms):
                vm.mem_write(0x20000000, seed)
                vm.mem_write(0x200015c0, bytes([model]))
                vm.mem_write(0x20000562, struct.pack("<H", hw))
                vm.mem_write(0x2000375e, struct.pack("<HH", a, b))
                vm.mem_write(0x200015d4, struct.pack("<I", 0x20005000))
                vm.mem_write(0x2000501c, struct.pack("<H", frequency))
                vm.mem_write(0x20000e9e, bytes([errors, 0xa5, good, bad]))
                vm.mem_write(0x20000ea4, bytes.fromhex("3412efbe"))
                vm.mem_write(0x20000eb4, struct.pack("<I", 0x12345678))
                calls[index].clear()
                if index == 0:
                    vm.reg_write(UC_ARM_REG_SP, 0x2000f000)
                    vm.reg_write(UC_ARM_REG_LR, SENTINEL_LR)
                    vm.emu_start(0x0802adbf, SENTINEL_LR & ~1, count=2000)
                    pc = vm.reg_read(UC_ARM_REG_PC)
                    self.assertIn(pc, (0x0802ae9a, 0x0802b076), fixture)
                    ready = int(pc == 0x0802ae9a)
                else:
                    actual = call_thumb(vm, symbols["r128_tip_sample_ready"], sp=0x2000f000)
                    self.assertEqual(vm.reg_read(UC_ARM_REG_PC), SENTINEL_LR & ~1)
                    self.assertEqual(actual, ready, fixture)
            self.assertEqual(*calls, fixture)
            self.assertEqual(bytes(vms[0].mem_read(0x20000000, 0xe000)),
                             bytes(vms[1].mem_read(0x20000000, 0xe000)), fixture)


if __name__ == "__main__": unittest.main(verbosity=2)
