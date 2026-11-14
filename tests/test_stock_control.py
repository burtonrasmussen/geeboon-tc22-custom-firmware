#!/usr/bin/env python3
"""Compare complete stock control entry and recovered C with isolated helpers.

The PID implementation and electrical probe helpers are not validated by stubs:
their exact arguments, call order, and surrounding SRAM effects are checked here.
"""
import random
import struct
import unittest
from unicorn import UC_HOOK_CODE
from unicorn.arm_const import UC_ARM_REG_PC, UC_ARM_REG_LR, UC_ARM_REG_R0, UC_ARM_REG_R1
from test_differential import init_uc_with_stock, compile_c_for_uc, call_thumb, C_CODE_BASE, SENTINEL_LR

HELPERS = {
    "Tip_DetectModel": (0x0802f6c4, "unsigned char", "void", 0),
    "GPIO_ResetBits": (0x0802f890, "void", "unsigned int a, unsigned short b", 2),
    "ADC_ResetTcFilter": (0x0802e8a4, "void", "void", 0),
    "PID_ResetIntegrator": (0x0802efe4, "void", "void", 0),
    "Tip_ApplyCalibration": (0x0802f1f0, "void", "void", 0),
    "Tool_IsWakeTriggered": (0x0802fa1c, "unsigned char", "void", 0),
    "Tool_IsInStand": (0x0802f9cc, "unsigned char", "void", 0),
    "Tool_DetectInit": (0x0802f5a0, "void", "void", 0),
    "PB15_AuxOn": (0x0802f566, "void", "void", 0),
    "Thermocouple_GetTargetTemp": (0x0802ad28, "unsigned short", "void", 0),
    "PID_UpdateFromPreset": (0x0802ef42, "unsigned short", "float a, float b", 2),
}


class StockControl(unittest.TestCase):
    def test_states_probe_results_override_and_ramp(self):
        stubs = "\n".join(ret + " " + name + "(" + args + ") {" +
                          ("return 0;" if ret != "void" else "") + "}"
                          for name, (_, ret, args, _) in HELPERS.items())
        code, syms = compile_c_for_uc(["reconstruction/control128.c", "reconstruction/tip_gate128.c"], stubs)
        vms = [init_uc_with_stock(mclass=True), init_uc_with_stock(mclass=True)]
        vms[1].mem_write(C_CODE_BASE, code)
        calls = [[], []]
        returns = {}
        for index, vm in enumerate(vms):
            for name, (stock, _, _, nargs) in HELPERS.items():
                address = stock if index == 0 else syms[name]
                def helper(uc, address, size, ctx):
                    index, name, nargs = ctx
                    args = tuple(uc.reg_read(r) for r in (UC_ARM_REG_R0, UC_ARM_REG_R1)[:nargs])
                    calls[index].append((name, args))
                    if name in returns: uc.reg_write(UC_ARM_REG_R0, returns[name])
                    uc.reg_write(UC_ARM_REG_PC, uc.reg_read(UC_ARM_REG_LR))
                vm.hook_add(UC_HOOK_CODE, helper, (index, name, nargs), begin=address, end=address)
            vm.ctl_remove_cache(0x08000000, 0x08100000)
        seed = bytes(vms[0].mem_read(0x20000000, 0xe000))
        rng = random.Random(0x2af4e)
        for case in range(3000):
            model = rng.randrange(8)
            state = case % 5
            errors = rng.choice((0, 0, 0, 1, 3, 0xfe, 0xff))
            frequency = rng.choice((0, 1, 2, 10, 60, 255))
            detected = rng.choice((0, 1, 2, 3, 254, 255))
            returns.update(Tip_DetectModel=detected, Tool_IsWakeTriggered=rng.randrange(2),
                           Tool_IsInStand=rng.randrange(2), Thermocouple_GetTargetTemp=rng.randrange(65536),
                           PID_UpdateFromPreset=rng.randrange(65536))
            image = bytearray(seed)
            def put(address, fmt, *values): struct.pack_into(fmt, image, address - 0x20000000, *values)
            put(0x200015c0, "<B", model)
            put(0x200015c4, "<H", rng.choice((0, 1, 50, 65535)))
            put(0x200015d4, "<I", 0x20005000)
            put(0x2000375e, "<HH", 1000, 1000)
            put(0x20005000, "<HH", rng.choice((0, 150, 350, 65535)), rng.choice((0, 100, 200, 450, 65535)))
            put(0x2000501a, "<HH", rng.randrange(65536), frequency)
            put(0x20000440, "<B", rng.randrange(256))
            put(0x20000e9d, "<BBBBB", rng.randrange(2), errors, state, 255, 2)
            put(0x20000ea4, "<HH", 123, rng.choice((0, 0, 0, 1, 500, 65535)))
            put(0x20000eac, "<H", rng.choice((0, 1, 119, 120, 121, 65535)))
            put(0x20000eb4, "<I", 987)
            for address in (0x20000ebc, 0x20000ec4, 0x20000ecc):
                put(address, "<f", rng.choice((-20.0, 0.0, 149.9, 200.0, 349.9, 350.0, 450.0, 70000.0)))
            put(0x20000ed0 + model, "<B", rng.randrange(256))
            put(0x20000ed8 + model, "<B", rng.randrange(256))
            for index, vm in enumerate(vms):
                vm.mem_write(0x20000000, bytes(image))
                calls[index].clear()
                call_thumb(vm, 0x0802adbe if index == 0 else syms["r128_control_step"], sp=0x2000f000)
                self.assertEqual(vm.reg_read(UC_ARM_REG_PC), SENTINEL_LR & ~1, case)
            self.assertEqual(*calls, (case, model, state, errors, frequency, detected))
            self.assertEqual(bytes(vms[0].mem_read(0x20000000, 0xe000)),
                             bytes(vms[1].mem_read(0x20000000, 0xe000)), case)


if __name__ == "__main__": unittest.main(verbosity=2)
