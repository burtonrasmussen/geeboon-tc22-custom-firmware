#!/usr/bin/env python3
"""TC22 v1.32 USB debug protocol host tool (Linux CDC ACM).

Frame: COBS([ver=1][type][seq:u16][len:u16][payload][crc16-CCITT]) + 0x00.
This tool intentionally uses only termios/select, not pyserial, so it works in
the project venv without extra packages.
"""

import argparse
import csv
import os
import select
import struct
import sys
import termios
import time

FRAME_MAGIC = 1
FRAME_MAX = 512

MSG_HELLO = 0x01
MSG_HELLO_ACK = 0x81
MSG_GET_INFO = 0x02
MSG_INFO = 0x82
MSG_GET_SNAPSHOT = 0x03
MSG_SNAPSHOT = 0x83
MSG_SET_STREAM = 0x04
MSG_STREAM_ACK = 0x84
MSG_STREAM = 0x85
MSG_CMD = 0x06
MSG_CMD_ACK = 0x86
MSG_PING = 0x07
MSG_PONG = 0x87
MSG_BOOT = 0x08
MSG_BOOT_ACK = 0x88
MSG_EXP_SAMPLE = 0x8A
MSG_MARK = 0x0A
MSG_ERROR = 0xFF

CMD_BOOT = 0x01
CMD_SAVE_SETTINGS = 0x02
CMD_SET_LOOP = 0x30
CMD_MARK = 0x31
STREAM_MASK_EXP = 0x0001

SNAP = struct.Struct("<IhhHHHHHhhhhhHHBBBB")
EXP = struct.Struct("<IhhhhHHHHHhHBBBBhhhH")


def crc16(data: bytes) -> int:
    crc = 0xFFFF
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if crc & 0x8000 else (crc << 1) & 0xFFFF
    return crc


def cobs_encode(data: bytes) -> bytes:
    out = bytearray([0])
    code_idx = 0
    code = 1
    for b in data:
        if b == 0:
            out[code_idx] = code
            code = 1
            code_idx = len(out)
            out.append(0)
        else:
            out.append(b)
            code += 1
            if code == 0xFF:
                out[code_idx] = code
                code = 1
                code_idx = len(out)
                out.append(0)
    out[code_idx] = code
    return bytes(out)


def cobs_decode(data: bytes) -> bytes:
    out = bytearray()
    i = 0
    while i < len(data):
        code = data[i]
        i += 1
        if code == 0:
            raise ValueError("zero inside COBS frame")
        for _ in range(1, code):
            if i >= len(data):
                raise ValueError("truncated COBS frame")
            out.append(data[i])
            i += 1
        if code < 0xFF and i < len(data):
            out.append(0)
    return bytes(out)


def build_frame(msg_type: int, seq: int, payload: bytes = b"") -> bytes:
    if len(payload) > FRAME_MAX - 8:
        raise ValueError("payload too large")
    head = struct.pack("<BBHH", FRAME_MAGIC, msg_type, seq & 0xFFFF, len(payload))
    body = head + payload
    return cobs_encode(body + struct.pack("<H", crc16(body))) + b"\x00"


def parse_exp(payload: bytes):
    if len(payload) != EXP.size:
        raise ValueError(f"exp sample length {len(payload)} != {EXP.size}")
    keys = ("ms", "set_c_x10", "raw_c_x10", "display_c_x10", "ambient_c_x10",
            "power_w_x10", "duty_permille", "current_ma", "vin_mv", "tip_mohm",
            "mos_c_x10", "pid_freq_hz", "state", "error", "tool", "flags",
            "pid_p_x1000", "pid_i_x1000", "pid_d_x1000", "pid_band_x10")
    return dict(zip(keys, EXP.unpack(payload)))


def parse_snapshot(payload: bytes):
    if len(payload) != SNAP.size:
        raise ValueError(f"snapshot length {len(payload)} != {SNAP.size}")
    keys = ("ms", "set_c_x10", "live_c_x10", "power_w_x10", "duty_permille",
            "current_ma", "vin_mv", "tip_mohm", "ambient_c_x10", "mos_c_x10",
            "pid_p_x1000", "pid_i_x1000", "pid_d_x1000", "pid_band_x10",
            "pid_freq_hz", "state", "error", "tool", "flags")
    return dict(zip(keys, SNAP.unpack(payload)))


class Link:
    def __init__(self, port: str, timeout: float = 1.0):
        self.port = port
        self.timeout = timeout
        self.fd = os.open(port, os.O_RDWR | os.O_NOCTTY)
        attrs = termios.tcgetattr(self.fd)
        attrs[0] = 0
        attrs[1] = 0
        attrs[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
        attrs[3] = 0
        attrs[4] = termios.B115200
        attrs[5] = termios.B115200
        termios.tcsetattr(self.fd, termios.TCSANOW, attrs)
        self.seq = 1
        self.buf = bytearray()
        # The app starts USBD lazily on VBUS and sends a text banner on
        # configuration. Let the first configuration settle, then discard any
        # banner bytes already queued.
        time.sleep(0.35)
        try:
            while True:
                r, _, _ = select.select([self.fd], [], [], 0)
                if not r:
                    break
                os.read(self.fd, 4096)
        except BlockingIOError:
            pass

    def close(self):
        os.close(self.fd)

    def send(self, msg_type: int, payload: bytes = b""):
        os.write(self.fd, build_frame(msg_type, self.seq, payload))
        self.seq = (self.seq + 1) & 0xFFFF

    def _frames(self, deadline):
        while True:
            end = self.buf.find(b"\x00")
            if end >= 0:
                enc = bytes(self.buf[:end])
                del self.buf[:end + 1]
                if not enc:
                    continue
                try:
                    frame = cobs_decode(enc)
                except ValueError:
                    continue
                if len(frame) < 8 or frame[0] != FRAME_MAGIC:
                    continue
                msg_type, _seq, length = struct.unpack_from("<BHH", frame, 1)
                if len(frame) != 6 + length + 2:
                    continue
                body = frame[:6 + length]
                crc = struct.unpack_from("<H", frame, 6 + length)[0]
                if crc != crc16(body):
                    continue
                yield msg_type, frame[6:6 + length]
                continue
            remain = deadline - time.monotonic()
            if remain <= 0:
                return
            r, _, _ = select.select([self.fd], [], [], remain)
            if not r:
                return
            try:
                chunk = os.read(self.fd, 4096)
            except BlockingIOError:
                continue
            if not chunk:
                return
            self.buf.extend(chunk)

    def request(self, msg_type, payload, expect, timeout=None):
        self.send(msg_type, payload)
        deadline = time.monotonic() + (timeout if timeout is not None else self.timeout)
        for t, p in self._frames(deadline):
            if t == MSG_ERROR:
                raise RuntimeError(f"device error {p[0] if p else '?'}: {p[1:].decode(errors='replace')}")
            if t == expect:
                return p
        raise TimeoutError(f"no response type 0x{expect:02x}")

    def info(self):
        p = self.request(MSG_GET_INFO, b"", MSG_INFO)
        fw, boot, hw, proto, max_frame, tx, rx = struct.unpack_from("<HHHHHHH", p, 0)
        uid = p[14:26].hex().upper()
        return {"fw": fw, "boot": boot, "hw": hw, "protocol": proto,
                "max_frame": max_frame, "tx_ring": tx, "rx_ring": rx, "uid": uid}

    def hello(self):
        # The first HELLO can race the lazy USBD configuration; it is
        # idempotent, so retry once rather than failing the first command.
        last = None
        for _ in range(2):
            try:
                p = self.request(MSG_HELLO, struct.pack("<HH", 1, FRAME_MAX),
                                 MSG_HELLO_ACK)
                fw, proto, max_frame, caps, tx, rx = struct.unpack_from("<HHHIHH", p, 0)
                return {"fw": fw, "protocol": proto, "max_frame": max_frame,
                        "caps": caps, "tx_ring": tx, "rx_ring": rx}
            except TimeoutError as exc:
                last = exc
                time.sleep(0.25)
        raise last

    def set_loop(self, hz, seconds=300):
        """Temporarily override PID/PWM frequency; hz=0 restores the preset."""
        p = self.request(MSG_CMD, bytes([CMD_SET_LOOP]) + struct.pack("<HH", hz, seconds),
                         MSG_CMD_ACK)
        if len(p) < 3 or p[0] != CMD_SET_LOOP:
            raise RuntimeError(f"bad SET_LOOP ack {p!r}")
        return struct.unpack_from("<H", p, 1)[0]

    def mark(self, label):
        self.send(MSG_CMD, bytes([CMD_MARK]) + label.encode("ascii", "replace")[:16])

    def snapshot(self):
        return parse_snapshot(self.request(MSG_GET_SNAPSHOT, b"", MSG_SNAPSHOT))

    def stream(self, rate, count=0, csv_path=None):
        self.send(MSG_SET_STREAM, struct.pack("<HH", rate, 0))
        deadline = time.monotonic() + self.timeout
        ack = None
        for t, p in self._frames(deadline):
            if t == MSG_STREAM_ACK:
                ack = struct.unpack("<H", p)[0]
                break
        if ack is None:
            raise TimeoutError("no STREAM_ACK")
        print(f"streaming at {ack} Hz (Ctrl-C to stop)", file=sys.stderr)
        f = None
        writer = None
        if csv_path:
            f = open(csv_path, "w", newline="")
            writer = csv.DictWriter(f, fieldnames=list(parse_snapshot(b"\0" * SNAP.size).keys()))
            writer.writeheader()
        n = 0
        try:
            while count == 0 or n < count:
                for t, p in self._frames(time.monotonic() + 1.0):
                    if t == MSG_STREAM:
                        s = parse_snapshot(p)
                        if writer:
                            writer.writerow(s)
                        else:
                            print(f"{s['ms']:8d} {s['live_c_x10']/10:6.1f}C "
                                  f"set={s['set_c_x10']/10:6.1f} pwr={s['power_w_x10']/10:6.1f}W "
                                  f"duty={s['duty_permille']/10:5.1f}% state={s['state']} err=0x{s['error']:02x}")
                        n += 1
                        if count and n >= count:
                            break
        except KeyboardInterrupt:
            pass
        finally:
            self.send(MSG_SET_STREAM, struct.pack("<HH", 0, 0))
            if f:
                f.close()

    def capture(self, loop_hz, rate, seconds, csv_path, events_path=None):
        """High-rate experiment capture with single-key event markers.

        Keys: p=pin, g=ground plane, a=air, m=mark, q=stop. Events are written
        with the host wall time and the most recent device ms timestamp.
        """
        events_path = events_path or (csv_path + ".events.csv")
        self.set_loop(loop_hz, seconds + 10 if seconds else 300)
        self.send(MSG_SET_STREAM, struct.pack("<HH", rate, STREAM_MASK_EXP))
        deadline = time.monotonic() + self.timeout
        ack = None
        for t, p in self._frames(deadline):
            if t == MSG_STREAM_ACK:
                ack = struct.unpack("<H", p)[0]
                break
        if ack is None:
            raise TimeoutError("no STREAM_ACK")
        print(f"capture: loop={loop_hz} Hz stream_ack={ack} Hz -> {csv_path}", file=sys.stderr)
        print("keys: p=pin g=ground a=air m=mark q=stop", file=sys.stderr)

        fields = ["host_time"] + list(parse_exp(b"\0" * EXP.size).keys())
        f = open(csv_path, "w", newline="")
        writer = csv.DictWriter(f, fieldnames=fields)
        writer.writeheader()
        ef = open(events_path, "w", newline="")
        ew = csv.writer(ef)
        ew.writerow(["host_time", "device_ms", "event"])

        stdin_fd = sys.stdin.fileno()
        stdin_tty = sys.stdin.isatty()
        old_term = None
        if stdin_tty:
            old_term = termios.tcgetattr(stdin_fd)
            new_term = termios.tcgetattr(stdin_fd)
            new_term[3] &= ~(termios.ICANON | termios.ECHO)
            new_term[6][termios.VMIN] = 0
            new_term[6][termios.VTIME] = 0
            termios.tcsetattr(stdin_fd, termios.TCSANOW, new_term)

        labels = {"p": "pin", "g": "ground", "a": "air", "m": "mark"}
        last_ms = 0
        started = time.monotonic()
        last_print = 0.0
        n = 0
        try:
            while True:
                if seconds and (time.monotonic() - started) >= seconds:
                    break
                if stdin_tty:
                    r, _, _ = select.select([stdin_fd], [], [], 0)
                    if r:
                        ch = os.read(stdin_fd, 1).decode(errors="ignore").lower()
                        if ch == "q":
                            break
                        if ch in labels:
                            ev = labels[ch]
                            self.mark(ev)
                            ew.writerow([time.time(), last_ms, ev])
                            ef.flush()
                            print(f"mark {ev} @ device_ms={last_ms}", file=sys.stderr)
                for t, p in self._frames(time.monotonic() + 0.05):
                    if t == MSG_EXP_SAMPLE:
                        row = {"host_time": time.time(), **parse_exp(p)}
                        writer.writerow(row)
                        last_ms = row["ms"]
                        n += 1
                        now = time.monotonic()
                        if now - last_print >= 1.0:
                            print(f"  {row['ms']} ms  raw={row['raw_c_x10']/10:6.1f}C "
                                  f"disp={row['display_c_x10']/10:6.1f}C "
                                  f"pwr={row['power_w_x10']/10:5.1f}W duty={row['duty_permille']/10:5.1f}%",
                                  file=sys.stderr)
                            last_print = now
                    elif t == MSG_MARK:
                        # Device timestamped marker; local events already record it.
                        pass
        except KeyboardInterrupt:
            pass
        finally:
            self.send(MSG_SET_STREAM, struct.pack("<HH", 0, 0))
            try:
                self.set_loop(0, 0)
            except Exception:
                pass
            if old_term is not None:
                termios.tcsetattr(stdin_fd, termios.TCSANOW, old_term)
            f.close()
            ef.close()
            print(f"captured {n} samples -> {csv_path}", file=sys.stderr)


def main():
    ap = argparse.ArgumentParser(description="TC22 v1.32 USB debug protocol")
    ap.add_argument("--port", default="/dev/ttyACM0")
    ap.add_argument("--timeout", type=float, default=1.0)
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("hello")
    sub.add_parser("info")
    sub.add_parser("snap")
    p = sub.add_parser("stream")
    p.add_argument("rate", type=int, default=10, nargs="?")
    p.add_argument("--count", type=int, default=0)
    p.add_argument("--csv")
    c = sub.add_parser("capture")
    c.add_argument("--loop", type=int, default=373)
    c.add_argument("--rate", type=int, default=373)
    c.add_argument("--seconds", type=int, default=120)
    c.add_argument("--csv", required=True)
    c.add_argument("--events")
    sub.add_parser("boot")
    args = ap.parse_args()

    link = Link(args.port, args.timeout)
    try:
        if args.cmd == "hello":
            print(link.hello())
        elif args.cmd == "info":
            print(link.info())
        elif args.cmd == "snap":
            print(link.snapshot())
        elif args.cmd == "stream":
            link.stream(args.rate, args.count, args.csv)
        elif args.cmd == "capture":
            link.capture(args.loop, args.rate, args.seconds, args.csv, args.events)
        elif args.cmd == "boot":
            link.send(MSG_BOOT)
            try:
                link.request(MSG_BOOT, b"", MSG_BOOT_ACK, timeout=0.5)
            except Exception:
                pass
            print("boot requested; device will reset into GEEBOON-MSD")
    finally:
        link.close()


if __name__ == "__main__":
    main()
