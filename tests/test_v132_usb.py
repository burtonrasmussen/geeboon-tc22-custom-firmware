#!/usr/bin/env python3
"""v1.32 USB acceptance checks for the GD32F30x classic USBD stack.

The intentional delta from the v1.31 image is vector 36: IRQ 20
(USB_LP_CAN1_RX0) now points at the USBD interrupt handler instead of the
stock UsageFault spin. Everything else verified here is the preserved TC22
CDC contract (VID/PID, banner, API symbols) plus the RAM/flash budget.

These checks are static/image-level. They do not flash hardware and do not
claim USB enumeration; that remains a bench test.
"""

from pathlib import Path
import struct
import subprocess
import unittest

ROOT = Path(__file__).resolve().parents[1]
import sys
sys.path.insert(0, str(ROOT / "tests"))
from v132_deltas import (V132_BANNER, V132_BCD_DEVICE, V132_PID, V132_USBD_VECTOR,
                         V132_VID, V132_VECTOR_DELTAS)

TOOLCHAIN = Path(__file__).resolve().parents[1] / "tools/toolchain" / "gcc-arm-none-eabi-9-2019-q4-major" / "bin"
NM = TOOLCHAIN / "arm-none-eabi-nm"
APP_BASE = 0x0800C000
IMAGE_BYTES = 369152
USB_API = ("usb_debug_init", "usb_debug_poll", "usb_debug_write",
           "usb_debug_tx_dropped", "usb_debug_rx_dropped",
           "usb_debug_is_configured")


def load_symbols(stem):
    out = {}
    for line in subprocess.check_output([str(NM), "-n", str(ROOT / "build" / f"{stem}.elf")],
                                        text=True).splitlines():
        parts = line.split()
        if len(parts) == 3:
            out[parts[2]] = int(parts[0], 16)
    return out


class V132Usb(unittest.TestCase):
    def _image(self, stem):
        image = (ROOT / "build" / f"{stem}.bin").read_bytes()
        self.assertEqual(len(image), IMAGE_BYTES, f"{stem}: image length changed")
        return image, load_symbols(stem)

    def test_vector36_is_the_only_usb_vector_delta(self):
        for stem in ("tc22_fw", "tc22_fw_dryrun"):
            with self.subTest(stem=stem):
                image, syms = self._image(stem)
                self.assertEqual(syms["g_isr_vector"], APP_BASE)
                self.assertEqual(V132_USBD_VECTOR, 36)
                self.assertEqual(V132_VECTOR_DELTAS, {36: "USB_LP_CAN1_RX0_IRQHandler"})
                target = struct.unpack_from("<I", image, V132_USBD_VECTOR * 4)[0]
                self.assertEqual(target, syms["USB_LP_CAN1_RX0_IRQHandler"] | 1,
                                 "vector 36 must dispatch the USBD handler")
                self.assertNotEqual(target, syms["Default_Handler"] | 1)
                self.assertTrue(APP_BASE <= (target & ~1) < syms["_etext"])
                # The classic USBD is IRQ 20 / vector 36. The old USBFS
                # controller's IRQ 42/67 (vectors 58/83) must not be linked.
                self.assertFalse([name for name in syms if "USBFS" in name],
                                 "USBD build must not reference the USBFS core")
                self.assertNotIn("USBFS_IRQHandler", syms)

    def test_cdc_contract_and_banner(self):
        for stem in ("tc22_fw", "tc22_fw_dryrun"):
            with self.subTest(stem=stem):
                image, syms = self._image(stem)
                desc = image[syms["cdc_dev_desc"] - APP_BASE:
                             syms["cdc_dev_desc"] - APP_BASE + 18]
                self.assertEqual(desc[0], 0x12)
                self.assertEqual(desc[1], 0x01)
                self.assertEqual(struct.unpack_from("<H", desc, 8)[0], V132_VID)
                self.assertEqual(struct.unpack_from("<H", desc, 10)[0], V132_PID)
                self.assertEqual(struct.unpack_from("<H", desc, 12)[0], V132_BCD_DEVICE)
                self.assertIn(V132_BANNER, image)
                for name in USB_API:
                    self.assertIn(name, syms, f"missing preserved API symbol {name}")
                self.assertIn("usbd_isr", syms)
                self.assertIn("USB_LP_CAN1_RX0_IRQHandler", syms)
                for name in ("usb_protocol_init", "usb_protocol_poll", "usb_protocol_log"):
                    self.assertIn(name, syms, f"missing protocol symbol {name}")

    def test_ram_and_flash_budget(self):
        for stem in ("tc22_fw", "tc22_fw_dryrun"):
            with self.subTest(stem=stem):
                _, syms = self._image(stem)
                self.assertEqual(syms["_edata"], syms["_sdata"], ".data must stay 0 B")
                self.assertEqual(syms["_sdata"], syms["_sbss"],
                                 ".data/.bss boundary moved")
                self.assertLessEqual(syms["_ebss"] + 0x200, syms["_estack"],
                                     "less than 512 B reserved for MSP")
                self.assertLessEqual(syms["_usb_bss_end"] - syms["_usb_bss_start"],
                                     0x2000, "USB state exceeds the 8 KB USBRAM region")
                self.assertLessEqual(syms["_etext"], 0x08040900,
                                     "reconstructed code overlaps style assets")


if __name__ == "__main__":
    unittest.main(verbosity=2)
