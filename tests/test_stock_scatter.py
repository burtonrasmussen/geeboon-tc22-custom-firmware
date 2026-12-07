#!/usr/bin/env python3
"""Byte-level scatter-loader comparisons, independent of application startup."""
import hashlib
import random
import struct
import unittest
import sys
from pathlib import Path
from unicorn.arm_const import UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R9, UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_PC
from test_differential import init_uc_with_stock, compile_c_for_uc, C_CODE_BASE, SENTINEL_LR
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools" / "verify"))
from scatter_reference import stock_data


class StockScatter(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.code, cls.symbols = compile_c_for_uc(["reconstruction/scatter128.c"])

    def test_extracted_scatter_matches_verified_stock_slice(self):
        data, compressed, start = stock_data()
        asset = (Path(__file__).resolve().parents[1] / "build/reconstruction/stock-scatter.bin").read_bytes()
        self.assertEqual(len(asset), 1635)
        self.assertEqual(hashlib.sha256(asset).hexdigest(),
                         hashlib.sha256(compressed).hexdigest())
        self.assertEqual(asset, compressed)
        self.assertEqual(start, 0x08038198)

    def setUp(self):
        self.vms = [init_uc_with_stock(mclass=True), init_uc_with_stock(mclass=True)]
        self.vms[1].mem_write(C_CODE_BASE, self.code)

    def blob(self, address, data):
        for vm in self.vms:
            vm.mem_write(address, bytes(data))

    def call(self, name, record, static_base=0):
        outputs = []
        for i, vm in enumerate(self.vms):
            vm.reg_write(UC_ARM_REG_R0, record)
            # Explicit C argument is the stock R9 implicit ABI input.
            vm.reg_write(UC_ARM_REG_R1, static_base)
            vm.reg_write(UC_ARM_REG_R9, static_base)
            vm.reg_write(UC_ARM_REG_SP, 0x2000f000)
            vm.reg_write(UC_ARM_REG_LR, SENTINEL_LR)
            address = {"zero": 0x0802b69e, "decompress": 0x08037910}[name] if i == 0 else self.symbols["r128_scatter_" + name]
            vm.emu_start(address | 1, SENTINEL_LR & ~1, timeout=1000000, count=200000)
            self.assertEqual(vm.reg_read(UC_ARM_REG_PC), SENTINEL_LR & ~1)
            outputs.append(vm.reg_read(UC_ARM_REG_R0))
        self.assertEqual(*outputs)
        self.assertEqual(bytes(self.vms[0].mem_read(0x20000000, 0xe000)),
                         bytes(self.vms[1].mem_read(0x20000000, 0xe000)))

    def test_original_two_records_on_dirty_ram(self):
        for pattern in (0, 0xa5, 0xff):
            self.blob(0x20000000, bytes([pattern]) * 0xe000)
            self.call("zero", 0x08037a78)
            self.assertEqual(bytes(self.vms[0].mem_read(0x20001e24, 0x1ce4)), bytes(0x1ce4))
            self.assertEqual(bytes(self.vms[0].mem_read(0x20003b08, 64)), bytes([pattern]) * 64)
            self.call("decompress", 0x08037a88)
            self.assertEqual(bytes(self.vms[0].mem_read(0x20000000, 0x1e22)), stock_data()[0])
            self.assertEqual(bytes(self.vms[0].mem_read(0x20001e22, 2)), bytes([pattern]) * 2)

    def test_zero_lengths_alignment_and_relative_destinations(self):
        for length in range(4, 80):
            for relative in (False, True):
                self.blob(0x20005000, bytes([0xa5]) * 128)
                destination = 1 if relative else 0x20005000
                self.blob(0x20006000, struct.pack("<3I", length, destination, 0))
                self.call("zero", 0x20006000, 0x20005000 if relative else 0)
                self.assertEqual(bytes(self.vms[0].mem_read(0x20005000, length)), bytes(length))
                self.assertEqual(self.vms[0].mem_read(0x20005000 + length, 1), b"\xa5")

    def test_literal_overlap_extended_counts_and_distances(self):
        rng = random.Random(0x37910)
        # Each record starts with a literal prefix, then references that output.
        for prefix_length in (1, 2, 3, 31, 257):
            prefix = bytes(rng.randrange(256) for _ in range(prefix_length))
            for match_count in (3, 4, 16, 17, 272):
                for distance in (1, prefix_length):
                    stream = bytearray()
                    if prefix_length <= 2:
                        stream += bytes([prefix_length + 1])
                    else:
                        stream += bytes([0, prefix_length - 2])
                    stream += prefix
                    high = distance >> 8
                    count_field = min(15, match_count - 2)
                    # Zero literals is encoded as one; force extended distance
                    # too, covering both compact and extended representations.
                    for extended in (False, True):
                        control = (count_field << 4) | ((3 if extended else high) << 2) | 1
                        encoded = stream + bytes([control])
                        if count_field == 15:
                            encoded += bytes([match_count - 17])
                        encoded += bytes([distance & 255])
                        if extended: encoded += bytes([high])
                        self.blob(0x20005000, bytes([0xa5]) * 1024)
                        self.blob(0x20006000, struct.pack("<3I", 0x100, (len(encoded) << 1) | 1, 0))
                        self.blob(0x20006100, encoded)
                        self.call("decompress", 0x20006000, 0x20005000)
                        expected = bytearray(prefix)
                        for _ in range(match_count): expected.append(expected[-distance])
                        self.assertEqual(bytes(self.vms[0].mem_read(0x20005000, len(expected))), bytes(expected))


if __name__ == "__main__":
    unittest.main(verbosity=2)
