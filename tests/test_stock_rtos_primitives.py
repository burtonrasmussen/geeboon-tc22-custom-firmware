#!/usr/bin/env python3
"""Execute recovered C and original v1.28 instructions on identical inputs.

No stock helper is substituted for a C dependency. Compare SRAM byte-for-byte,
BASEPRI/PRIMASK and ordered peripheral writes after every returning call. The
emulator is not evidence of the physical MCU's implemented priority-bit width.
"""
import hashlib
import json
from pathlib import Path
import random
import struct
import unittest

from unicorn import UC_HOOK_MEM_WRITE
from unicorn.arm_const import (
    UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3,
    UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_PC,
    UC_ARM_REG_BASEPRI, UC_ARM_REG_PRIMASK,
)
from test_differential import (
    init_uc_with_stock, compile_c_for_uc, C_CODE_BASE, SENTINEL_LR,
)

ROOT = Path(__file__).resolve().parents[1]
RAM = 0x20000000
LIMIT = 0xe000  # Exclude only the invocation scratch stack above this address.
BASE = 0x2000387c
ARENA = 0x20005000
STOCK = {
    "list_init": 0x08032d98, "item_init": 0x08032db2,
    "list_insert_end": 0x08032db8, "list_insert": 0x08032dd4,
    "list_remove": 0x08032e2c, "enter_critical": 0x080308a6,
    "exit_critical": 0x080308be, "setup_tick": 0x08030908,
    "suspend_all": 0x08030ce4, "switch_context": 0x08030eb4,
    "init_stack": 0x0803084c,
    "increment_tick": 0x08030dc6, "resume_all": 0x08030cf8,
    "delay": 0x08030c14, "malloc": 0x08032be4,
    "free": 0x08032ce8, "create_task": 0x08030a6c,
}


class StockRTOSPrimitives(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        manifest = json.loads((ROOT / "reference/v128.json").read_text())
        data = (ROOT / manifest["image"]["path"]).read_bytes()
        if hashlib.sha256(data).hexdigest() != manifest["image"]["sha256"]:
            raise RuntimeError("Stock reference has changed; refusing comparison")
        cls.code, cls.symbols = compile_c_for_uc(
            ["reconstruction/rtos128.c", "reconstruction/rtos128_port.S"],
            extra_cflags=("-fno-strict-aliasing",))

    def setUp(self):
        self.stock = init_uc_with_stock(mclass=True)
        self.recovered = init_uc_with_stock(mclass=True)
        for vm in (self.stock, self.recovered):
            self.assertEqual(vm.reg_read(UC_ARM_REG_PC), 0x080363d8,
                             "Stock initialization did not reach main")
        self.recovered.mem_write(C_CODE_BASE, self.code)
        self.writes = [[], []]
        self.stack_lr_locations = set()
        for index, vm in enumerate((self.stock, self.recovered)):
            def record(uc, access, address, size, value, user_data):
                if address >= 0x40000000:
                    self.writes[user_data].append((address, size, value))
            vm.hook_add(UC_HOOK_MEM_WRITE, record, user_data=index)

    def word(self, address, value):
        for vm in (self.stock, self.recovered):
            vm.mem_write(address, struct.pack("<I", value & 0xffffffff))

    def blob(self, address, data):
        for vm in (self.stock, self.recovered):
            vm.mem_write(address, data)

    def get(self, address):
        return struct.unpack("<I", self.stock.mem_read(address, 4))[0]

    def call(self, name, *args, returns=False, relocate_stack_lr=None,
             created_task_handle=None):
        self.writes[0].clear()
        self.writes[1].clear()
        results = []
        for vm, address in ((self.stock, STOCK[name]),
                            (self.recovered, self.symbols["r128_" + name])):
            # Keep invocations isolated; emulator_guard independently checks
            # correctness when translated blocks are reused.
            vm.ctl_remove_cache(0x08000000, 0x08100000)
            for reg, value in zip((UC_ARM_REG_R0, UC_ARM_REG_R1,
                                   UC_ARM_REG_R2, UC_ARM_REG_R3),
                                  tuple(args) + (0,) * (4 - len(args))):
                vm.reg_write(reg, value)
            vm.reg_write(UC_ARM_REG_SP, 0x2000f000)
            if len(args) > 4:
                vm.mem_write(0x2000f000, struct.pack("<" + "I" * (len(args) - 4), *args[4:]))
            vm.reg_write(UC_ARM_REG_LR, SENTINEL_LR)
            vm.emu_start(address | 1, SENTINEL_LR & ~1,
                         timeout=1000000, count=30000)
            self.assertEqual(vm.reg_read(UC_ARM_REG_PC), SENTINEL_LR & ~1,
                             f"{name}: did not return within instruction/time limit")
            results.append(vm.reg_read(UC_ARM_REG_R0))
        if returns:
            self.assertEqual(*results, f"{name}: return value")
        if created_task_handle is not None and results[0] == 1:
            tcb = self.get(created_task_handle)
            self.assertEqual(tcb, struct.unpack("<I", self.recovered.mem_read(created_task_handle, 4))[0])
            # Initial SP is top-64; the LR slot is top-12 (initial SP+52).
            self.stack_lr_locations.add(self.get(tcb) + 52)
        expected = bytes(self.stock.mem_read(RAM, LIMIT))
        actual = bytearray(self.recovered.mem_read(RAM, LIMIT))
        if relocate_stack_lr is not None:
            offset = relocate_stack_lr - RAM
            # Check BOTH pointers before translating this single relocation.
            self.assertEqual(struct.unpack_from("<I", expected, offset)[0], 0x0803086d)
            self.assertEqual(struct.unpack_from("<I", actual, offset)[0],
                             self.symbols["r128_task_exit_error"] | 1)
            struct.pack_into("<I", actual, offset, 0x0803086d)
        for location in self.stack_lr_locations:
            offset = location - RAM
            original = struct.unpack_from("<I", expected, offset)[0]
            translated = struct.unpack_from("<I", actual, offset)[0]
            if original == 0x0803086d and translated == (self.symbols["r128_task_exit_error"] | 1):
                struct.pack_into("<I", actual, offset, original)
        if expected != actual:
            changed = [RAM + i for i, (a, b) in enumerate(zip(expected, actual)) if a != b]
            detail = [(hex(a), expected[a - RAM], actual[a - RAM]) for a in changed[:12]]
            self.fail(f"{name}{args}: SRAM differs (address, stock, C): {detail}")
        self.assertEqual(self.writes[0], self.writes[1], f"{name}: MMIO write order")
        for reg in (UC_ARM_REG_BASEPRI, UC_ARM_REG_PRIMASK):
            self.assertEqual(self.stock.reg_read(reg), self.recovered.reg_read(reg),
                             f"{name}: interrupt mask register {reg}")
        return results[0]

    def test_list_sequences(self):
        rng = random.Random(0x128)
        list_addr = ARENA
        self.blob(ARENA, rng.randbytes(0x1000))
        self.call("list_init", list_addr)
        available = [ARENA + 0x100 + 24 * i for i in range(48)]
        active = []
        for _ in range(500):
            if active and (not available or rng.random() < .45):
                item = rng.choice(active)
                # Exercise removal of the list's current iteration item.
                if rng.random() < .5:
                    self.word(list_addr + 4, item)
                self.call("list_remove", item, returns=True)
                active.remove(item)
                available.append(item)
            else:
                item = available.pop()
                self.call("item_init", item)
                self.word(item, rng.choice([0, 1, 2, 3, 0xfffffffe, 0xffffffff]))
                # Sorted insertion needs a sorted list: use it in this sequence.
                self.call("list_insert", list_addr, item)
                active.append(item)
        for item in active:
            self.call("list_remove", item, returns=True)
        self.assertEqual(self.get(list_addr), 0)

    def test_insert_end_at_each_index(self):
        for selected_index in range(7):
            self.blob(ARENA, bytes(0x1000))
            self.call("list_init", ARENA)
            items = [ARENA + 0x100 + 24 * i for i in range(6)]
            for item in items:
                self.call("item_init", item)
                self.call("list_insert_end", ARENA, item)
            self.word(ARENA + 4, (items + [ARENA + 8])[selected_index])
            new_item = ARENA + 0x300
            self.call("item_init", new_item)
            self.call("list_insert_end", ARENA, new_item)
            self.call("list_remove", new_item, returns=True)

    def test_critical_nesting_and_masks(self):
        for nesting in (0, 1, 2, 0xaaaaaaaa, 0xfffffffe, 0xffffffff):
            for basepri in (0, 0x0b, 0x40, 0xff):
                for primask in (0, 1):
                    for name in ("enter_critical", "exit_critical"):
                        with self.subTest(nesting=nesting, basepri=basepri,
                                          primask=primask, name=name):
                            self.word(0x20001718, nesting)
                            for vm in (self.stock, self.recovered):
                                vm.reg_write(UC_ARM_REG_BASEPRI, basepri)
                                vm.reg_write(UC_ARM_REG_PRIMASK, primask)
                            self.call(name)

    def test_tick_write_order(self):
        for initial in (0, 7, 0xffffffff):
            self.word(0xe000e010, initial)
            self.word(0xe000e014, initial)
            self.word(0xe000e018, initial)
            self.call("setup_tick")
            self.assertEqual(self.writes[0], [
                (0xe000e010, 4, 0), (0xe000e018, 4, 0),
                (0xe000e014, 4, 119999), (0xe000e010, 4, 7)])

    def test_suspend_wraparound(self):
        for initial in (0, 1, 2, 0xfffffffe, 0xffffffff):
            self.word(BASE + 0xd4, initial)
            self.call("suspend_all")
            self.assertEqual(self.get(BASE + 0xd4), (initial + 1) & 0xffffffff)

    def test_priority_selection_and_round_robin(self):
        # All nonempty combinations of the five actual stock priorities.
        for bitmap in range(1, 32):
            self.blob(BASE, bytes(0x104))
            self.blob(ARENA, bytes(0x1000))
            owners = {}
            for priority in range(5):
                list_addr = BASE + 0x2c + priority * 20
                self.call("list_init", list_addr)
                if bitmap & (1 << priority):
                    owners[priority] = []
                    for index in range(3):
                        item = ARENA + priority * 0x100 + index * 24
                        owner = 0x20007000 + priority * 0x100 + index * 0x50
                        owners[priority].append(owner)
                        self.word(item + 12, owner)
                        self.call("list_insert_end", list_addr, item)
            self.word(BASE + 0xb8, bitmap)
            priority = bitmap.bit_length() - 1
            for iteration in range(9):
                self.word(BASE + 0xc4, 1)
                self.call("switch_context")
                self.assertEqual(self.get(BASE + 0x28), owners[priority][iteration % 3])
            for suspended in (1, 2, 0xffffffff):
                self.word(BASE + 0xd4, suspended)
                self.word(BASE + 0xc4, 0)
                self.call("switch_context")
                self.assertEqual(self.get(BASE + 0xc4), 1)

    def test_initial_stack_preserves_unused_words(self):
        rng = random.Random(0x3084c)
        top = ARENA + 0x100
        for entry in (0x080362c8, 0x080362c9, 0x080363c1):
            for arg in (0, 0x20000430, 0xffffffff):
                self.blob(ARENA, rng.randbytes(0x200))
                self.call("init_stack", top, entry, arg,
                          returns=True, relocate_stack_lr=top - 12)
                # Remove the intentional relocation before any further comparison.
                self.word(top - 12, 0)

    def create(self, priority, words=64, name=b"task\0", entry=0x080363c1):
        self.blob(ARENA, name + bytes(32))
        self.word(ARENA + 0x40, 0)
        result = self.call("create_task", entry, ARENA, words, 0x20000430,
                           priority, ARENA + 0x40, returns=True,
                           created_task_handle=ARENA + 0x40)
        return result, self.get(ARENA + 0x40)

    def test_heap_sequences_and_exhaustion(self):
        rng = random.Random(0x32be4)
        allocated = []
        for size in (0, 0x80000000, 0xffffffff, 0x7fffffff, 0x1800, 1, 7, 8, 9):
            pointer = self.call("malloc", size, returns=True)
            if pointer:
                allocated.append(pointer)
        for _ in range(500):
            if allocated and rng.random() < .45:
                pointer = allocated.pop(rng.randrange(len(allocated)))
                self.call("free", pointer)
                # Immediately repeated free must be ignored by both.
                self.call("free", pointer)
            else:
                pointer = self.call("malloc", rng.choice([1, 8, 16, 17, 76, 128, 512, 2048, 6144]), returns=True)
                if pointer:
                    allocated.append(pointer)
        for pointer in allocated:
            self.call("free", pointer)
        self.call("free", 0)
        self.assertEqual(self.get(0x20001e24 + 12), 6128)
        self.assertEqual(self.call("malloc", 6120, returns=True), 0x20001e48)
        self.assertEqual(self.call("malloc", 1, returns=True), 0)

    def test_create_tasks_matches_stock_names_priorities_and_heap(self):
        tasks = []
        for priority, words, name in (
                (2, 512, b"panel\0"), (3, 512, b"main\0"),
                (5, 128, b"key\0"), (6, 128, b"communicat\0"),
                (0, 128, b"IDLE\0")):
            result, tcb = self.create(priority, words, name)
            self.assertEqual(result, 1)
            self.assertEqual(self.get(tcb + 0x2c), min(priority, 4))
            tasks.append(tcb)
        self.assertEqual(self.get(BASE + 0x28), tasks[3])
        self.assertEqual(self.create(4, 512)[0], 0xffffffff)

    def test_task_name_boundary_and_allocation_failures(self):
        for name in (b"\0", b"123456789012345\0", b"abcdefghijklmnopMORE\0"):
            result, _ = self.create(0xffffffff, 64, name)
            self.assertEqual(result, 1)
        # Heap reset is a fixture operation, not an RTOS API: no tasks exist.
        self.blob(0x20001e24, bytes(0x1818))
        self.blob(BASE, bytes(0x104))
        self.stack_lr_locations.clear()
        self.assertEqual(self.create(1, 65535)[0], 0xffffffff)
        # Stack fits but leaves no room for its TCB; stock frees that stack.
        self.assertEqual(self.create(1, 1520)[0], 0xffffffff)
        self.assertEqual(self.get(0x20001e24 + 12), 6128)

    def start_fixture(self):
        tasks = []
        for priority in (0, 2, 4, 4):
            result, tcb = self.create(priority)
            self.assertEqual(result, 1)
            tasks.append(tcb)
        self.word(0x20001718, 0)
        self.word(BASE + 0xbc, 1)
        self.word(BASE + 0xd0, 0xffffffff)
        return tasks

    def test_delay_tick_rollover_and_timeslicing(self):
        self.start_fixture()
        self.word(BASE + 0xb4, 0xfffffff0)
        for delay in (32, 3, 20):
            self.call("delay", delay)
            self.call("switch_context")
        for _ in range(80):
            switch = self.call("increment_tick", returns=True)
            if switch:
                self.call("switch_context")
        self.assertEqual(self.get(BASE + 0xb4), 64)
        self.assertEqual(self.get(BASE + 0xc8), 1)
        self.call("delay", 0)

    def test_resume_pending_events_and_ticks(self):
        tasks = self.start_fixture()
        blocked = tasks[-1]
        self.call("delay", 12)
        self.call("switch_context")
        self.call("suspend_all")
        self.call("suspend_all")
        self.call("list_insert_end", BASE, blocked + 0x18)
        for _ in range(20):
            self.call("increment_tick", returns=True)
        self.call("resume_all", returns=True)
        self.assertEqual(self.get(BASE + 0xd4), 1)
        self.call("resume_all", returns=True)
        self.assertEqual(self.get(BASE + 0xb4), 20)
        self.assertEqual(self.get(BASE + 0xc0), 0)
        self.assertEqual(self.get(BASE), 0)
        self.call("switch_context")
        # Task creation while scheduler running: a higher priority requests PendSV.
        self.word(BASE + 0x28, tasks[0])
        self.assertEqual(self.create(4, 64)[0], 1)

    def test_tick_removes_event_item_when_delay_expires(self):
        tasks = self.start_fixture()
        blocked = tasks[-1]
        self.call("delay", 2)
        self.call("switch_context")
        event_list = ARENA + 0x200
        self.call("list_init", event_list)
        self.call("list_insert", event_list, blocked + 0x18)
        self.call("increment_tick", returns=True)
        self.call("increment_tick", returns=True)
        self.assertEqual(self.get(event_list), 0)

    def test_long_scheduler_sequences(self):
        self.start_fixture()
        self.word(BASE + 0xb4, 0xfffffff0)
        rng = random.Random(0x30dc6)
        for _ in range(1000):
            if rng.random() < .35 and self.get(self.get(BASE + 0x28) + 0x2c) != 0:
                self.call("delay", rng.choice((0, 1, 2, 10, 32, 0xffffffff)))
                self.call("switch_context")
            elif rng.random() < .15:
                self.call("suspend_all")
                for _ in range(rng.randrange(1, 8)):
                    self.call("increment_tick", returns=True)
                self.call("resume_all", returns=True)
                self.call("switch_context")
            else:
                if self.call("increment_tick", returns=True):
                    self.call("switch_context")

    def test_resume_before_scheduler_and_underflow(self):
        for depth in (0, 1, 2, 0xffffffff):
            self.word(BASE + 0xd4, depth)
            self.call("resume_all", returns=True)
            self.assertEqual(self.get(BASE + 0xd4), (depth - 1) & 0xffffffff)


if __name__ == "__main__":
    unittest.main(verbosity=2)
