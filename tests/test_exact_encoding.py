#!/usr/bin/env python3
"""Regenerate small original runtime regions byte-for-byte from assembly source.

Only link addresses are fixed to stock. No instructions/data are copied into
the result. These standalone comparison artifacts are not application images.
"""
import hashlib
import json
from pathlib import Path
import subprocess
import unittest
from test_differential import ARM_GCC, ARM_OBJCOPY

ROOT = Path(__file__).resolve().parents[1]


class ExactEncoding(unittest.TestCase):
    def check_region(self, name, source, start, end, entry, targets):
        manifest = json.loads((ROOT / "reference/v128.json").read_text())
        meta = manifest["image"]
        stock = (ROOT / meta["path"]).read_bytes()
        self.assertEqual(hashlib.sha256(stock).hexdigest(), meta["sha256"])
        base = int(meta["base"], 0)
        output = ROOT / "build/reconstruction"
        output.mkdir(parents=True, exist_ok=True)
        elf = output / f"exact-{name}.elf"
        binary = output / f"exact-{name}.bin"
        command = [ARM_GCC, "-mcpu=cortex-m3", "-mthumb", "-nostdlib",
                   str(ROOT / source), f"-Wl,-Ttext={start:#x}", f"-Wl,-e,{entry}"]
        command += [f"-Wl,--defsym,{symbol}={address:#x}" for symbol, address in targets.items()]
        subprocess.run(command + ["-o", str(elf)], check=True, capture_output=True)
        subprocess.run([ARM_OBJCOPY, "-O", "binary", "--only-section=.text",
                        str(elf), str(binary)], check=True)
        actual = binary.read_bytes()
        self.assertEqual(len(actual), end - start)
        self.assertEqual(actual, stock[start - base:end - base])

    def test_exception_port_136_bytes(self):
        self.check_region("port", "reconstruction/rtos128_port.S",
                          0x08032b5c, 0x08032be4, "r128_pendsv",
                          {"r128_switch_context": 0x08030eb5})

    def test_reset_entry_16_bytes(self):
        self.check_region("reset", "reconstruction/reset128_entry.S",
                          0x08037d1c, 0x08037d2c, "r128_reset_entry",
                          {"r128_system_init": 0x08037989,
                           "r128_application_runtime": 0x08037f55})


if __name__ == "__main__":
    unittest.main(verbosity=2)
