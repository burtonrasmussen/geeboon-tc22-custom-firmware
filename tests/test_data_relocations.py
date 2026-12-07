#!/usr/bin/env python3
"""Audit initialized data, all 152 callback words and 108 string words.

Function-name mappings check table wiring, not equivalence of every callback.
The stock table includes multiple C wrappers for one original function; these
are recorded explicitly in reference/v128-data-relocations.json.
"""
import json
from pathlib import Path
import struct
import sys
import unittest
from unicorn import UC_HOOK_MEM_WRITE
from unicorn.arm_const import UC_ARM_REG_PC
from test_differential import init_uc_with_stock, compile_c_for_uc, call_thumb, C_CODE_BASE, SENTINEL_LR
from test_full_system_diff import load_nm_symbols
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools" / "verify"))
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tests"))
from scatter_reference import stock_data
from v131_deltas import (V131_INIT_BYTE_DELTAS, V131_ITEM_VIS_DELTAS,
                          V131_STRING_DELTAS, V133_DATA_PTR_DELTAS)

ROOT = Path(__file__).resolve().parents[1]


def _read_c_string(vm, address, limit=512):
    """Read a NUL-terminated C string from the VM (bounded)."""
    data = bytearray()
    for _ in range(limit):
        byte = bytes(vm.mem_read(address + len(data), 1))
        data.extend(byte)
        if byte == b"\x00":
            return bytes(data)
    raise AssertionError(f"unterminated C string at {address:#x}")


def assert_initialized_data(test, vm, symbols):
    original = stock_data()[0]
    reference = json.loads((ROOT / "reference/v128-data-relocations.json").read_text())
    meta = json.loads((ROOT / "reference/v128.json").read_text())["image"]
    test.assertEqual(reference["reference_sha256"], meta["sha256"])
    test.assertEqual(len(reference["relocations"]), 260)
    normalized = bytearray(vm.mem_read(0x20000000, len(original)))
    seen_deltas = set()
    for record in reference["relocations"]:
        address = int(record["sram_address"], 0)
        old = int(record["stock_value"], 0)
        offset = address - 0x20000000
        test.assertEqual(struct.unpack_from("<I", original, offset)[0], old)
        actual = struct.unpack_from("<I", normalized, offset)[0]
        if record["kind"] == "function":
            test.assertEqual(actual, symbols[record["c_symbol"]] | 1, record)
        else:
            expected = bytes.fromhex(record["bytes_hex"])
            replacement = V131_STRING_DELTAS.get(expected)
            if replacement is None:
                test.assertEqual(bytes(vm.mem_read(actual, len(expected))), expected, record)
            else:
                # Intentional v1.31 label: compare the full NUL-terminated string
                # (lengths differ, so a fixed-length read would run into neighbours).
                test.assertEqual(_read_c_string(vm, actual), replacement, record)
                seen_deltas.add(expected)
        struct.pack_into("<I", normalized, offset, old)
    # Intentional v1.31 menu_item_t.vis callbacks (stock has NULL there).
    seen_vis = set()
    for address, (symbol, stock_value) in V131_ITEM_VIS_DELTAS.items():
        offset = address - 0x20000000
        actual = struct.unpack_from("<I", normalized, offset)[0]
        test.assertEqual(actual, symbols[symbol] | 1,
                         f"v1.31 vis pointer mismatch at {address:#x}")
        struct.pack_into("<I", normalized, offset, stock_value)
        seen_vis.add(address)
    test.assertEqual(seen_vis, set(V131_ITEM_VIS_DELTAS),
                     "tests/v131_deltas.py is stale: vis-pointer deltas do not match")

    # Intentional v1.33/v2.0 data-pointer replacements (e.g. extended Tool Settings list).
    seen_ptrs = set()
    for address, (symbol, stock_value) in V133_DATA_PTR_DELTAS.items():
        offset = address - 0x20000000
        actual = struct.unpack_from("<I", normalized, offset)[0]
        test.assertEqual(actual, symbols[symbol],
                         f"v1.33 data pointer mismatch at {address:#x}")
        struct.pack_into("<I", normalized, offset, stock_value)
        seen_ptrs.add(address)
    test.assertEqual(seen_ptrs, set(V133_DATA_PTR_DELTAS),
                     "tests/v131_deltas.py is stale: data-pointer deltas do not match")

    # Intentional inline unit-label bytes (no pointer indirection to normalize).
    seen_bytes = set()
    for address, (stock_byte, new_byte) in V131_INIT_BYTE_DELTAS.items():
        offset = address - 0x20000000
        test.assertEqual(normalized[offset], new_byte,
                         f"v1.31 unit byte mismatch at {address:#x}")
        normalized[offset] = stock_byte
        seen_bytes.add(address)
    test.assertEqual(seen_bytes, set(V131_INIT_BYTE_DELTAS),
                     "tests/v131_deltas.py is stale: inline byte deltas do not match")
    test.assertEqual(bytes(normalized), original,
                     "Non-pointer initialized data differs from stock")
    test.assertEqual(seen_deltas, set(V131_STRING_DELTAS),
                     "tests/v131_deltas.py is stale: relocated-string deltas do not match")
    return bytes(normalized)


class DataRelocations(unittest.TestCase):
    def test_full_initialized_data_after_pointer_relocation(self):
        original = stock_data()[0]
        reference = json.loads((ROOT / "reference/v128-data-relocations.json").read_text())
        meta = json.loads((ROOT / "reference/v128.json").read_text())["image"]
        self.assertEqual(reference["reference_sha256"], meta["sha256"])
        self.assertEqual(len(reference["relocations"]), 260)
        for stem in ("tc22_fw", "tc22_fw_dryrun"):
            with self.subTest(stem=stem):
                symbols = load_nm_symbols(ROOT / "build" / f"{stem}.nm")
                links = [f"-Wl,--defsym,{name}={symbols[name] | 1:#x}" for name in
                         ("UI_MenuInitTables", "UI_EnterTheme0", "UI_EnterTheme1")]
                code, staged = compile_c_for_uc(["reconstruction/data128.c"], extra_cflags=links)
                vm = init_uc_with_stock(mclass=True)
                vm.mem_write(0x0800c000, (ROOT / "build" / f"{stem}.bin").read_bytes())
                vm.mem_write(0x20000000, stock_data()[0])
                vm.mem_write(symbols["_sbss"], bytes(symbols["_ebss"] - symbols["_sbss"]))
                vm.mem_write(C_CODE_BASE, code)
                vm.ctl_remove_cache(0x08000000, 0x08100000)
                writes = []
                vm.hook_add(UC_HOOK_MEM_WRITE, lambda uc, access, address, size, value, data:
                            writes.append(address) if address >= 0x40000000 else None)
                call_thumb(vm, staged["r128_relocate_data"], sp=0x2000f000)
                self.assertEqual(vm.reg_read(UC_ARM_REG_PC), SENTINEL_LR & ~1)
                self.assertEqual(writes, [], "Data relocation touched MMIO")
                assert_initialized_data(self, vm, symbols)


if __name__ == "__main__":
    unittest.main(verbosity=2)
