#!/usr/bin/env python3
"""Compare IRQ dispatch, access widths and side-effect order with stock.

ADC/PID/sensor helper bodies are isolated here to expose missing/reordered calls;
their integrated effects require the separate normal-build control comparison.
"""
import struct
import unittest
from unicorn import UC_HOOK_CODE, UC_HOOK_MEM_READ, UC_HOOK_MEM_WRITE, UC_MEM_READ
from unicorn.arm_const import UC_ARM_REG_R0, UC_ARM_REG_PC, UC_ARM_REG_LR
from test_differential import init_uc_with_stock, compile_c_for_uc, call_thumb, C_CODE_BASE, SENTINEL_LR

HELPERS = {
    "ADC_CalcAvgCurrent": 0x08031d90,
    "ADC_ProcessDmaWindow": 0x08031b1e,
    "ADC_SampleSwitch": 0x0802b584,
    "Tool_ReadStandSensor": 0x0802f99a,
    "Tool_ReadTiltSensor": 0x0802f9d8,
    "Heater_SetPWM": 0x0802e660,
    "Graph_SampleAndFilter": 0x0802b1e4,
}


class StockHeaterIRQ(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        stubs = "\n".join("void " + name + ("(unsigned short value) {(void)value;}" if name == "Heater_SetPWM" else "(void) {}") for name in HELPERS)
        cls.code, cls.symbols = compile_c_for_uc(["reconstruction/heater_irq128.c"], stubs)

    def setUp(self):
        self.vms = [init_uc_with_stock(mclass=True), init_uc_with_stock(mclass=True)]
        self.vms[1].mem_write(C_CODE_BASE, self.code)
        self.events = [[], []]
        for i, vm in enumerate(self.vms):
            def memory(uc, access, address, size, value, index):
                if address >= 0x40000000:
                    if access == UC_MEM_READ:
                        value = int.from_bytes(uc.mem_read(address, size), "little")
                    self.events[index].append((access, address, size, value))
            vm.hook_add(UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE, memory, i)
            for name, stock in HELPERS.items():
                address = stock if i == 0 else self.symbols[name]
                def called(uc, address, size, context):
                    index, label = context
                    arg = uc.reg_read(UC_ARM_REG_R0) if label == "Heater_SetPWM" else None
                    self.events[index].append(("call", label, arg))
                    if index == 0: uc.reg_write(UC_ARM_REG_PC, uc.reg_read(UC_ARM_REG_LR))
                vm.hook_add(UC_HOOK_CODE, called, (i, name), begin=address, end=address)
            vm.ctl_remove_cache(0x08000000, 0x08100000)

    def compare(self, which, status, enabled, duty, pb5):
        for i, vm in enumerate(self.vms):
            for address, value in [(0x40012c10, status), (0x40012c0c, enabled),
                                   (0x20000eb4, duty), (0x40010c08, pb5 << 5)]:
                vm.mem_write(address, struct.pack("<I", value))
            vm.mem_write(0x20001e20, b"\xa5")
            self.events[i].clear()
            address = ((0x0802e3a4 if which == "update" else 0x0802e3de) if i == 0
                       else self.symbols["r128_heater_" + which + "_irq"])
            call_thumb(vm, address, sp=0x2000f000)
            self.assertEqual(vm.reg_read(UC_ARM_REG_PC), SENTINEL_LR & ~1)
        self.assertEqual(*self.events, (which, status, enabled, duty, pb5))
        self.assertEqual(bytes(self.vms[0].mem_read(0x20000000, 0xe000)),
                         bytes(self.vms[1].mem_read(0x20000000, 0xe000)))

    def test_all_pending_enable_combinations(self):
        for status in range(32):
            for enabled in range(32):
                for which in ("update", "compare"):
                    self.compare(which, status, enabled, 0x123403e8 if enabled & 1 else 0, status & 1)

    def test_compare_sensor_and_control_call_order(self):
        self.compare("compare", 8, 8, 1000, 1)
        self.assertEqual([e[1] for e in self.events[0] if e[0] == "call"],
                         ["ADC_SampleSwitch", "Tool_ReadStandSensor", "Tool_ReadTiltSensor",
                          "Heater_SetPWM", "Graph_SampleAndFilter"])


if __name__ == "__main__":
    unittest.main(verbosity=2)
