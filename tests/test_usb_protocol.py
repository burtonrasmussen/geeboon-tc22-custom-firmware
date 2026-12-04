#!/usr/bin/env python3
"""Host-side checks for the v1.32 USB protocol framing and snapshot layout."""

import struct
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import tc22_usb as proto  # noqa: E402


class UsbProtocol(unittest.TestCase):
    def test_crc_ccitt_vector(self):
        self.assertEqual(proto.crc16(b"123456789"), 0x29B1)

    def test_cobs_roundtrip(self):
        for data in (b"", b"\x00", b"\x00\x00", b"abc", bytes(range(256)) * 2):
            enc = proto.cobs_encode(data)
            self.assertNotIn(b"\x00", enc, "COBS payload must not contain a delimiter")
            self.assertEqual(proto.cobs_decode(enc), data)

    def test_frame_roundtrip_and_crc_reject(self):
        frame = proto.build_frame(proto.MSG_PING, 0x1234, b"\x00abc\x00")
        self.assertTrue(frame.endswith(b"\x00"))
        enc = frame[:-1]
        body = proto.cobs_decode(enc)
        msg_type, seq, length = struct.unpack_from("<BHH", body, 1)
        self.assertEqual((msg_type, seq, length), (proto.MSG_PING, 0x1234, 5))
        self.assertEqual(body[6:11], b"\x00abc\x00")
        crc = struct.unpack_from("<H", body, 6 + length)[0]
        self.assertEqual(crc, proto.crc16(body[:6 + length]))
        bad = bytearray(body)
        bad[-1] ^= 0xFF
        self.assertNotEqual(proto.crc16(bad[:-2]), struct.unpack_from("<H", bad, len(bad) - 2)[0])

    def test_snapshot_layout(self):
        self.assertEqual(proto.SNAP.size, 36)
        values = list(range(1, 20))
        s = proto.parse_snapshot(proto.SNAP.pack(*values))
        self.assertEqual(s["ms"], 1)
        self.assertEqual(s["flags"], 19)
        self.assertEqual(len(s), 19)

    def test_experiment_sample_layout(self):
        self.assertEqual(proto.EXP.size, 38)
        values = list(range(1, 21))
        s = proto.parse_exp(proto.EXP.pack(*values))
        self.assertEqual(s["ms"], 1)
        self.assertEqual(s["raw_c_x10"], 3)
        self.assertEqual(s["display_c_x10"], 4)
        self.assertEqual(s["pid_freq_hz"], 12)
        self.assertEqual(s["pid_band_x10"], 20)
        self.assertEqual(len(s), 20)

    def test_experiment_constants(self):
        self.assertEqual(proto.MSG_EXP_SAMPLE, 0x8A)
        self.assertEqual(proto.STREAM_MASK_EXP, 0x0001)
        self.assertEqual(proto.CMD_SET_LOOP, 0x30)
        self.assertEqual(proto.CMD_PID_STEP, 0x10)
        self.assertEqual(proto.CMD_PID_RELAY, 0x11)
        self.assertEqual(proto.CMD_PID_GAINS, 0x12)
        self.assertEqual(proto.CMD_PID_FAST, 0x13)
        self.assertEqual(proto.CMD_PID_DOB, 0x14)
        self.assertEqual(proto.CMD_TIP_PING, 0x20)
        self.assertEqual(proto.CMD_BENCH_ABORT, 0x32)
        self.assertEqual(proto.CMD_BENCH_DOCK, 0x33)

    def test_bench_payload_packing(self):
        ping = struct.pack("<BHHHHH", proto.CMD_TIP_PING, 900, 100, 2000, 650, 300)
        self.assertEqual(len(ping), 11)
        step = struct.pack("<BHH", proto.CMD_PID_STEP, 250, 20)
        self.assertEqual(len(step), 5)
        relay = struct.pack("<BHHHBH", proto.CMD_PID_RELAY, 250, 30, 500, 5, 320)
        self.assertEqual(len(relay), 10)
        dock = struct.pack("<BBH", proto.CMD_BENCH_DOCK, 1, 180)
        self.assertEqual(len(dock), 4)

    def test_constants_match_firmware_contract(self):
        self.assertEqual(proto.FRAME_MAGIC, 1)
        self.assertEqual(proto.FRAME_MAX, 512)
        self.assertEqual(proto.MSG_HELLO, 0x01)
        self.assertEqual(proto.MSG_STREAM, 0x85)
        self.assertEqual(proto.MSG_BOOT, 0x08)


if __name__ == "__main__":
    unittest.main(verbosity=2)
