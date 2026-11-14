#!/usr/bin/env python3
"""Compare the actual stock temperature-combination block at the bit level."""
import random
import struct
import unittest
from unicorn.arm_const import UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3, UC_ARM_REG_R4, UC_ARM_REG_R5, UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_PC
from test_differential import init_uc_with_stock, compile_c_for_uc, C_CODE_BASE, SENTINEL_LR


class StockTemperature(unittest.TestCase):
    def test_limits_signed_offsets_faults_and_float_edges(self):
        code, symbols = compile_c_for_uc(["reconstruction/temperature128.c"])
        stock, recovered = init_uc_with_stock(mclass=True), init_uc_with_stock(mclass=True)
        recovered.mem_write(C_CODE_BASE, code)
        stock.mem_write(0x200015d4, struct.pack("<I", 0x20005000))
        values = [0, 0x80000000, 1, 0x80000001, 0x4479bfff, 0x4479c000,
                  0x4479c001, 0x4479c002, 0x7f800000, 0xff800000,
                  0x7fc00001, 0xffc00001, 0x7f800001, 0xff800001]
        rng = random.Random(0x2b59e)
        fixtures = [(bits, ambient, offset, error) for bits in values
                    for ambient in (-32768, -265, 0, 265, 32767)
                    for offset in (-128, 0, 127) for error in (0, 1)]
        fixtures += [(rng.getrandbits(32), rng.randrange(-32768, 32768),
                      rng.randrange(-128, 128), rng.randrange(2)) for _ in range(500)]
        for bits, ambient, offset, error in fixtures:
            stock.mem_write(0x200005c8, struct.pack("<h", ambient))
            stock.mem_write(0x20005007, struct.pack("<b", offset))
            stock.mem_write(0x20000e9e, bytes([error]))
            stock.reg_write(UC_ARM_REG_R0, bits)
            stock.reg_write(UC_ARM_REG_R4, 0x200015d4)
            stock.reg_write(UC_ARM_REG_R5, 0x20000e4c)
            stock.reg_write(UC_ARM_REG_SP, 0x2000f000)
            stock.emu_start(0x0802b59f, 0x0802b5f4, count=10000)
            self.assertEqual(stock.reg_read(UC_ARM_REG_PC), 0x0802b5f4)
            for reg, value in zip((UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3),
                                  (bits, ambient & 0xffffffff, offset & 0xffffffff, error)):
                recovered.reg_write(reg, value)
            recovered.reg_write(UC_ARM_REG_SP, 0x2000f000)
            recovered.reg_write(UC_ARM_REG_LR, SENTINEL_LR)
            recovered.emu_start(symbols["r128_temperature_combine"] | 1, SENTINEL_LR & ~1, count=10000)
            self.assertEqual(recovered.reg_read(UC_ARM_REG_PC), SENTINEL_LR & ~1)
            expected = struct.unpack("<I", stock.mem_read(0x20000ec4, 4))[0]
            actual = recovered.reg_read(UC_ARM_REG_R0)
            self.assertEqual(actual, expected, (hex(bits), ambient, offset, error, hex(expected), hex(actual)))


if __name__ == "__main__":
    unittest.main(verbosity=2)
