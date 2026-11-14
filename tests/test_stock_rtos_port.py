#!/usr/bin/env python3
"""Differential exception-port boundaries and scheduler startup.

Execute every handler instruction; stop at SVC/EXC_RETURN emulator events.
Hardware frame stacking itself is separately modeled by the system harness.
"""
import struct
import unittest
from unicorn import UC_HOOK_INTR, UC_HOOK_CODE
from unicorn.arm_const import (
    UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3,
    UC_ARM_REG_R4, UC_ARM_REG_R5, UC_ARM_REG_R6, UC_ARM_REG_R7,
    UC_ARM_REG_R8, UC_ARM_REG_R9, UC_ARM_REG_R10, UC_ARM_REG_R11,
    UC_ARM_REG_MSP, UC_ARM_REG_PSP, UC_ARM_REG_CONTROL,
    UC_ARM_REG_BASEPRI, UC_ARM_REG_PRIMASK, UC_ARM_REG_FAULTMASK,
    UC_ARM_REG_LR, UC_ARM_REG_XPSR, UC_ARM_REG_PC,
)
import test_stock_rtos_primitives as primitives
from test_stock_rtos_primitives import STOCK, RAM, LIMIT, BASE

SAVED_REGS = (UC_ARM_REG_R4, UC_ARM_REG_R5, UC_ARM_REG_R6, UC_ARM_REG_R7,
              UC_ARM_REG_R8, UC_ARM_REG_R9, UC_ARM_REG_R10, UC_ARM_REG_R11)


class StockRTOSPort(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        primitives.StockRTOSPrimitives.setUpClass()

    def setUp(self):
        self.core = primitives.StockRTOSPrimitives()
        self.core.setUp()

    def compare(self, extra_relocations=()):
        c = self.core
        expected = bytes(c.stock.mem_read(RAM, LIMIT))
        actual = bytearray(c.recovered.mem_read(RAM, LIMIT))
        relocations = [(a, 0x0803086d, c.symbols["r128_task_exit_error"] | 1)
                       for a in c.stack_lr_locations] + list(extra_relocations)
        for address, stock_value, c_value in relocations:
            offset = address - RAM
            if struct.unpack_from("<I", expected, offset)[0] == stock_value:
                self.assertEqual(struct.unpack_from("<I", actual, offset)[0], c_value)
                struct.pack_into("<I", actual, offset, stock_value)
        differences = [hex(RAM + i) for i, (a, b) in enumerate(zip(expected, actual)) if a != b]
        self.assertFalse(differences, differences[:16])
        self.assertEqual(c.writes[0], c.writes[1])
        for reg in (UC_ARM_REG_BASEPRI, UC_ARM_REG_PRIMASK, UC_ARM_REG_FAULTMASK):
            self.assertEqual(c.stock.reg_read(reg), c.recovered.reg_read(reg))

    def event(self, vm, address, expected_event):
        events = []
        def interrupt(uc, number, data):
            events.append(number)
            uc.emu_stop()
        handle = vm.hook_add(UC_HOOK_INTR, interrupt)
        vm.ctl_remove_cache(0x08000000, 0x08100000)
        vm.emu_start(address | 1, 0, timeout=1000000, count=100000)
        vm.hook_del(handle)
        self.assertEqual(events, [expected_event])

    def prepare_handler(self, exception, lr=0xfffffffd):
        for vm in (self.core.stock, self.core.recovered):
            vm.reg_write(UC_ARM_REG_CONTROL, 0)
            vm.reg_write(UC_ARM_REG_XPSR, 0x01000000 | exception)
            vm.reg_write(UC_ARM_REG_MSP, 0x2000e800)
            vm.reg_write(UC_ARM_REG_LR, lr)
            vm.reg_write(UC_ARM_REG_BASEPRI, 0x40)

    def test_svc_restores_selected_task(self):
        c = self.core
        tasks = c.start_fixture()
        selected = tasks[-1]
        saved_sp = c.get(selected)
        words = [0x12340000 + i for i in range(8)]
        c.blob(saved_sp, struct.pack("<8I", *words))
        self.prepare_handler(11, 0xfffffff9)
        for vm, address in ((c.stock, 0x08032ba2), (c.recovered, c.symbols["r128_svc"])):
            self.event(vm, address, 8)
            self.assertEqual(vm.reg_read(UC_ARM_REG_PSP), saved_sp + 32)
            self.assertEqual(vm.reg_read(UC_ARM_REG_LR), 0xfffffffd)
            self.assertEqual([vm.reg_read(r) for r in SAVED_REGS], words)
        self.compare()

    def test_pendsv_saves_and_restores_frames(self):
        c = self.core
        tasks = c.start_fixture()
        outgoing = tasks[-1]
        incoming = tasks[-2]
        outgoing_sp, incoming_sp = c.get(outgoing), c.get(incoming)
        saved = [0x43210000 + i for i in range(8)]
        running = [0x76540000 + i for i in range(8)]
        c.blob(incoming_sp, struct.pack("<8I", *saved))
        self.prepare_handler(14)
        for vm, address in ((c.stock, 0x08032b5c), (c.recovered, c.symbols["r128_pendsv"])):
            vm.reg_write(UC_ARM_REG_PSP, outgoing_sp + 32)
            for reg, value in zip(SAVED_REGS, running):
                vm.reg_write(reg, value)
            self.event(vm, address, 8)
            self.assertEqual(vm.reg_read(UC_ARM_REG_PSP), incoming_sp + 32)
            self.assertEqual([vm.reg_read(r) for r in SAVED_REGS], saved)
            self.assertEqual(vm.reg_read(UC_ARM_REG_LR), 0xfffffffd)
        self.assertEqual(c.get(BASE + 0x28), incoming)
        self.assertEqual(bytes(c.stock.mem_read(outgoing_sp, 32)), struct.pack("<8I", *running))
        self.compare()

    def test_pendsv_while_suspended_preserves_task(self):
        c = self.core
        selected = c.start_fixture()[-1]
        c.word(BASE + 0xd4, 1)
        saved_sp = c.get(selected)
        self.prepare_handler(14)
        for vm, address in ((c.stock, 0x08032b5c), (c.recovered, c.symbols["r128_pendsv"])):
            vm.reg_write(UC_ARM_REG_PSP, saved_sp + 32)
            self.event(vm, address, 8)
            self.assertEqual(vm.reg_read(UC_ARM_REG_PSP), saved_sp + 32)
        self.assertEqual(c.get(BASE + 0x28), selected)
        self.assertEqual(c.get(BASE + 0xc4), 1)
        self.compare()

    def test_start_scheduler_reaches_svc_with_stock_state(self):
        c = self.core
        tasks = []
        for priority, words in ((2, 512), (3, 512), (5, 128), (6, 128)):
            result, tcb = c.create(priority, words)
            self.assertEqual(result, 1)
            tasks.append(tcb)
        c.word(0xe000ed08, 0x0800c000)
        c.word(0xe000ed20, 0x12345678)
        c.writes[0].clear()
        c.writes[1].clear()
        for vm, address in ((c.stock, 0x08030c90),
                            (c.recovered, c.symbols["r128_start_scheduler"])):
            vm.reg_write(UC_ARM_REG_CONTROL, 0)
            vm.reg_write(UC_ARM_REG_XPSR, 0x01000000)
            vm.reg_write(UC_ARM_REG_MSP, 0x2000f000)
            vm.reg_write(UC_ARM_REG_PRIMASK, 1)
            vm.reg_write(UC_ARM_REG_FAULTMASK, 1)
            self.event(vm, address, 2)
            self.assertEqual(vm.reg_read(UC_ARM_REG_MSP), 0x20003f08)
            self.assertEqual(vm.reg_read(UC_ARM_REG_PRIMASK), 0)
            self.assertEqual(vm.reg_read(UC_ARM_REG_FAULTMASK), 0)
        idle = c.get(BASE + 0x100)
        idle_sp = c.get(idle)
        c.stack_lr_locations.add(idle_sp + 52)
        self.compare([(idle_sp + 56, 0x08030efc, c.symbols["r128_idle_task"] & ~1)])
        self.assertEqual(c.get(BASE + 0x28), tasks[-1])
        self.assertEqual(c.get(BASE + 0xb0), 5)
        self.assertEqual(c.get(0x20001718), 0)
        self.assertEqual(c.get(BASE + 0xbc), 1)
        self.assertEqual(c.get(BASE + 0xd0), 0xffffffff)

    def test_tick_wrapper_matches_ui_tick_and_pendsv(self):
        c = self.core
        c.start_fixture()
        STOCK["port_tick"] = 0x080308ce
        STOCK["systick_vector"] = 0x08037a04
        for count in (0, 0xffffffff):
            c.word(0x20003acc, count)
            c.call("systick_vector")
            self.assertEqual(c.get(0x20003acc), (count + 1) & 0xffffffff)
        c.word(BASE + 0xd4, 1)
        c.call("port_tick")

    def test_idle_reclaims_terminated_task(self):
        c = self.core
        tasks = c.start_fixture()
        victim = tasks[1]
        c.call("list_remove", victim + 4, returns=True)
        c.call("list_insert_end", BASE + 0x14, victim + 4)
        c.word(BASE + 0x98, 1)
        free_before = c.get(0x20001e30)
        freed = (c.get(c.get(victim + 0x30) - 4) & 0x7fffffff) + (c.get(victim - 4) & 0x7fffffff)
        c.writes[0].clear()
        c.writes[1].clear()
        for vm, address in ((c.stock, 0x08030efc), (c.recovered, c.symbols["r128_idle_task"])):
            stopped = []
            def observe(uc, pc, size, data):
                def word(a):
                    return struct.unpack("<I", uc.mem_read(a, 4))[0]
                if (word(BASE + 0x98) == 0 and word(0x20001e30) == free_before + freed
                        and word(BASE + 0xd4) == 0 and word(0x20001718) == 0
                        and uc.reg_read(UC_ARM_REG_BASEPRI) == 0):
                    stopped.append(True)
                    uc.emu_stop()
            h = vm.hook_add(UC_HOOK_CODE, observe)
            vm.reg_write(UC_ARM_REG_MSP, 0x2000f000)
            vm.ctl_remove_cache(0x08000000, 0x08100000)
            vm.emu_start(address | 1, 0, timeout=1000000, count=20000)
            vm.hook_del(h)
            self.assertEqual(stopped, [True])
        self.compare()
        self.assertEqual(c.get(BASE + 0xb0), 3)


if __name__ == "__main__":
    unittest.main(verbosity=2)
