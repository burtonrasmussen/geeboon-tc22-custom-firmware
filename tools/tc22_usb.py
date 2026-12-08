#!/usr/bin/env python3
"""TC22 v1.32+ USB debug protocol host tool (Linux/Windows CDC ACM).

Frame: COBS([ver=1][type][seq:u16][len:u16][payload][crc16-CCITT]) + 0x00.
Uses termios/select on POSIX (zero extra dependencies) and falls back to
pyserial on Windows.
"""

import argparse
import csv
import os
import struct
import sys
import time

try:
    import select
    import termios
    _HAS_TERMIOS = True
except ImportError:
    select = None
    termios = None
    _HAS_TERMIOS = False

try:
    import serial
except ImportError:
    serial = None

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
CMD_CFG_READ = 0x03
CMD_CFG_WRITE = 0x04
CMD_PID_STEP = 0x10
CMD_PID_RELAY = 0x11
CMD_PID_GAINS = 0x12
CMD_PID_FAST = 0x13
CMD_PID_DOB = 0x14
CMD_TIP_PING = 0x20
CMD_SET_LOOP = 0x30
CMD_MARK = 0x31
CMD_BENCH_ABORT = 0x32
CMD_BENCH_DOCK = 0x33
STREAM_MASK_EXP = 0x0001

BENCH_MODE_NAMES = {
    0: "idle",
    1: "hold_zero",
    2: "ping_pre",
    3: "ping_heat",
    4: "ping_cool",
    5: "pid_step",
    6: "pid_relay",
    7: "fast_pid",
    8: "dob_ff",
}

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
        self.fd = None
        self.ser = None
        if _HAS_TERMIOS and os.name == "posix":
            self.fd = os.open(port, os.O_RDWR | os.O_NOCTTY)
            attrs = termios.tcgetattr(self.fd)
            attrs[0] = 0
            attrs[1] = 0
            attrs[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
            attrs[3] = 0
            attrs[4] = termios.B115200
            attrs[5] = termios.B115200
            termios.tcsetattr(self.fd, termios.TCSANOW, attrs)
        else:
            if serial is None:
                raise RuntimeError("pyserial is required on Windows (pip install pyserial)")
            self.ser = serial.Serial(port, baudrate=115200, timeout=0.05, write_timeout=1.0)
        self.seq = 1
        self.buf = bytearray()
        # The app starts USBD lazily on VBUS and sends a text banner on
        # configuration. Let the first configuration settle, then discard any
        # banner bytes already queued.
        time.sleep(0.35)
        self._drain_input()

    def _drain_input(self):
        if self.fd is not None:
            try:
                while True:
                    r, _, _ = select.select([self.fd], [], [], 0)
                    if not r:
                        break
                    os.read(self.fd, 4096)
            except BlockingIOError:
                pass
        elif self.ser is not None:
            self.ser.reset_input_buffer()

    def close(self):
        if self.fd is not None:
            os.close(self.fd)
            self.fd = None
        if self.ser is not None:
            self.ser.close()
            self.ser = None

    def send(self, msg_type: int, payload: bytes = b""):
        raw = build_frame(msg_type, self.seq, payload)
        if self.fd is not None:
            os.write(self.fd, raw)
        elif self.ser is not None:
            self.ser.write(raw)
        self.seq = (self.seq + 1) & 0xFFFF

    def _read_chunk(self, remain: float) -> bytes:
        if self.fd is not None:
            r, _, _ = select.select([self.fd], [], [], remain)
            if not r:
                return b""
            try:
                return os.read(self.fd, 4096)
            except BlockingIOError:
                return b""
        if self.ser is not None:
            self.ser.timeout = min(0.05, max(0.005, remain))
            waiting = self.ser.in_waiting
            return self.ser.read(max(1, waiting))
        return b""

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
            chunk = self._read_chunk(remain)
            if not chunk:
                if self.fd is not None:
                    return
                continue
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

    def capture(self, loop_hz, rate, seconds, csv_path, events_path=None, control_path=None):
        """High-rate experiment capture with single-key event markers.

        Keys: p=pin, g=ground plane, a=air, m=mark, q=stop. Events are written
        with the host wall time and the most recent device ms timestamp.
        """
        events_path = events_path or (csv_path + ".events.csv")
        if loop_hz:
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
        control_pos = 0
        if control_path:
            open(control_path, "w").close()

        stdin_tty = sys.stdin.isatty() and _HAS_TERMIOS
        old_term = None
        if stdin_tty:
            stdin_fd = sys.stdin.fileno()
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

        def poll_control():
            nonlocal control_pos
            if not control_path:
                return None
            try:
                if os.path.getsize(control_path) < control_pos:
                    control_pos = 0
                with open(control_path, "r") as cf:
                    cf.seek(control_pos)
                    data = cf.read()
                    control_pos = cf.tell()
            except FileNotFoundError:
                return None
            for line in data.splitlines():
                label = line.strip()
                if not label:
                    continue
                if label == "q":
                    return "q"
                self.mark(label[:16])
                ew.writerow([time.time(), last_ms, label[:16]])
                ef.flush()
                print(f"mark {label} @ device_ms={last_ms}", file=sys.stderr)
            return None

        try:
            while True:
                if seconds and (time.monotonic() - started) >= seconds:
                    break
                if poll_control() == "q":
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
            if loop_hz:
                try:
                    self.set_loop(0, 0)
                except Exception:
                    pass
            if old_term is not None:
                termios.tcsetattr(stdin_fd, termios.TCSANOW, old_term)
            f.close()
            ef.close()
            print(f"captured {n} samples -> {csv_path}", file=sys.stderr)

    def _start_exp_stream(self, rate):
        self.send(MSG_SET_STREAM, struct.pack("<HH", rate, STREAM_MASK_EXP))
        deadline = time.monotonic() + self.timeout
        for t, p in self._frames(deadline):
            if t == MSG_STREAM_ACK:
                return struct.unpack("<H", p)[0]
        raise TimeoutError("no STREAM_ACK")

    def cfg_read(self, domain: int, offset: int, length: int) -> bytes:
        out = bytearray()
        pos = 0
        while pos < length:
            chunk = min(48, length - pos)
            payload = struct.pack("<BBHB", CMD_CFG_READ, domain, offset + pos, chunk)
            resp = self.request(MSG_CMD, payload, MSG_CMD_ACK)
            if len(resp) < 2 + chunk or resp[0] != CMD_CFG_READ:
                raise RuntimeError(f"bad CFG_READ ack: {resp!r}")
            out.extend(resp[2:2 + chunk])
            pos += chunk
        return bytes(out)

    def cfg_write(self, domain: int, offset: int, data: bytes, save: bool = False) -> None:
        pos = 0
        total = len(data)
        while pos < total or (total == 0 and pos == 0):
            chunk = data[pos:pos + 48]
            is_last = (pos + len(chunk) >= total)
            payload = struct.pack("<BBHB", CMD_CFG_WRITE, domain, offset + pos,
                                  1 if (save and is_last) else 0) + chunk
            resp = self.request(MSG_CMD, payload, MSG_CMD_ACK)
            if not resp or resp[0] != CMD_CFG_WRITE:
                raise RuntimeError(f"bad CFG_WRITE ack: {resp!r}")
            pos += len(chunk)
            if total == 0:
                break

    def get_boost(self) -> dict:
        raw = self.cfg_read(1, 0x2E, 4)
        cfg_b, trig_w, min_c, max_c = raw[0], raw[1], raw[2], raw[3]
        return {
            "enable": bool(cfg_b & 1),
            "ratio_c_per_w": (cfg_b >> 1) * 0.1,
            "trigger_w": trig_w,
            "min_c": min_c,
            "max_c": max_c,
        }

    def set_boost(self, enable=None, trigger_w=None, min_c=None, max_c=None,
                  ratio=None, save: bool = True) -> dict:
        cur = self.get_boost()
        en = cur["enable"] if enable is None else bool(enable)
        tr = cur["trigger_w"] if trigger_w is None else max(1, min(100, int(trigger_w)))
        mn = cur["min_c"] if min_c is None else max(1, min(50, int(min_c)))
        mx = cur["max_c"] if max_c is None else max(1, min(50, int(max_c)))
        rt = cur["ratio_c_per_w"] if ratio is None else float(ratio)
        rt_x10 = max(1, min(50, int(round(rt * 10.0))))
        cfg_b = (1 if en else 0) | ((rt_x10 & 0x7F) << 1)
        self.cfg_write(1, 0x2E, bytes([cfg_b, tr, mn, mx]), save=save)
        return self.get_boost()

    def bench_abort(self):
        return self.request(MSG_CMD, struct.pack("<B", CMD_BENCH_ABORT), MSG_CMD_ACK)

    def bench_dock(self, enable: bool, timeout_s: int = 180):
        payload = struct.pack("<BBH", CMD_BENCH_DOCK, 1 if enable else 0, timeout_s)
        return self.request(MSG_CMD, payload, MSG_CMD_ACK)

    def bench_gains(self, p=None, i=None, d=None):
        if p is None:
            payload = struct.pack("<BHHH", CMD_PID_GAINS, 0, 0, 0)
        else:
            payload = struct.pack("<BHHH", CMD_PID_GAINS,
                                  int(round(p * 10.0)),
                                  int(round(i * 10.0)),
                                  int(round(d * 10.0)))
        return self.request(MSG_CMD, payload, MSG_CMD_ACK)

    def _parse_mark(self, payload: bytes):
        if len(payload) < 4:
            return 0, ""
        ms = struct.unpack_from("<I", payload, 0)[0]
        label = payload[4:].decode(errors="replace").rstrip("\x00")
        return ms, label

    def run_ping(self, csv_path, duty=900, pulse_ms=100, cool_ms=2000,
                 max_c=65.0, pre_ms=300, loop_hz=373, rate=373, events_path=None):
        """Run a firmware-sequenced cold thermal ping while docked."""
        events_path = events_path or (csv_path + ".events.csv")
        max_c_x10 = int(round(max_c * 10.0))
        total_s = int((pre_ms + pulse_ms + cool_ms) / 1000.0) + 15
        self.set_loop(loop_hz, total_s + 10)
        ack = self._start_exp_stream(rate)
        print(f"ping: loop={loop_hz} Hz stream={ack} Hz duty={duty}/1000 "
              f"pulse={pulse_ms}ms cool={cool_ms}ms cap={max_c:.1f}C -> {csv_path}",
              file=sys.stderr)

        fields = ["host_time"] + list(parse_exp(b"\0" * EXP.size).keys())
        f = open(csv_path, "w", newline="")
        writer = csv.DictWriter(f, fieldnames=fields)
        writer.writeheader()
        ef = open(events_path, "w", newline="")
        ew = csv.writer(ef)
        ew.writerow(["host_time", "device_ms", "event"])

        n = 0
        done = False
        err_msg = None
        try:
            payload = struct.pack("<BHHHHH", CMD_TIP_PING, duty, pulse_ms,
                                  cool_ms, max_c_x10, pre_ms)
            self.send(MSG_CMD, payload)
            deadline = time.monotonic() + (pre_ms + pulse_ms + cool_ms) / 1000.0 + 6.0
            while time.monotonic() < deadline and not done:
                for t, p in self._frames(time.monotonic() + 0.05):
                    if t == MSG_EXP_SAMPLE:
                        row = {"host_time": time.time(), **parse_exp(p)}
                        writer.writerow(row)
                        n += 1
                    elif t == MSG_MARK:
                        ms, label = self._parse_mark(p)
                        ew.writerow([time.time(), ms, label])
                        ef.flush()
                        print(f"  [MARK] {label} @ {ms} ms", file=sys.stderr)
                        if label in ("ping_done", "ping_err", "bench_abort"):
                            done = True
                            break
                    elif t == MSG_ERROR:
                        code = p[0] if p else 0
                        err_msg = p[1:].decode(errors="replace") if len(p) > 1 else ""
                        print(f"  [ERROR {code}] {err_msg}", file=sys.stderr)
                        done = True
                        break
        except KeyboardInterrupt:
            pass
        finally:
            try:
                self.bench_abort()
            except Exception:
                pass
            self.send(MSG_SET_STREAM, struct.pack("<HH", 0, 0))
            f.close()
            ef.close()
            print(f"ping captured {n} samples -> {csv_path}", file=sys.stderr)
        if err_msg is not None:
            raise RuntimeError(f"device rejected ping: {err_msg}")

    def run_pid_steps(self, csv_path, steps, hold_s=20, loop_hz=373, rate=373, events_path=None, pid=None):
        """Run a docked automated PID setpoint-step sequence."""
        events_path = events_path or (csv_path + ".events.csv")
        total_s = len(steps) * hold_s + 20
        if loop_hz:
            self.set_loop(loop_hz, min(total_s + 20, 300))
        if pid is not None:
            self.bench_gains(pid[0], pid[1], pid[2])
        ack = self._start_exp_stream(rate)
        self.bench_dock(True, min(total_s + 20, 300))
        pid_str = f" pid={pid}" if pid is not None else ""
        print(f"pid-steps: loop={loop_hz} Hz stream={ack} Hz steps={steps} "
              f"hold={hold_s}s{pid_str} -> {csv_path}", file=sys.stderr)

        fields = ["host_time"] + list(parse_exp(b"\0" * EXP.size).keys())
        f = open(csv_path, "w", newline="")
        writer = csv.DictWriter(f, fieldnames=fields)
        writer.writeheader()
        ef = open(events_path, "w", newline="")
        ew = csv.writer(ef)
        ew.writerow(["host_time", "device_ms", "event"])

        n = 0
        aborted = False
        try:
            for set_c in steps:
                if aborted:
                    break
                self.send(MSG_CMD, struct.pack("<BHH", CMD_PID_STEP, int(set_c), hold_s + 5))
                step_end = time.monotonic() + hold_s
                last_print = 0.0
                while time.monotonic() < step_end and not aborted:
                    for t, p in self._frames(time.monotonic() + 0.05):
                        if t == MSG_EXP_SAMPLE:
                            row = {"host_time": time.time(), **parse_exp(p)}
                            writer.writerow(row)
                            n += 1
                            now = time.monotonic()
                            if now - last_print >= 1.0:
                                print(f"  {row['ms']} ms  set={row['set_c_x10']/10:5.1f}C "
                                      f"raw={row['raw_c_x10']/10:6.1f}C "
                                      f"pwr={row['power_w_x10']/10:5.1f}W duty={row['duty_permille']/10:5.1f}%",
                                      file=sys.stderr)
                                last_print = now
                        elif t == MSG_MARK:
                            ms, label = self._parse_mark(p)
                            ew.writerow([time.time(), ms, label])
                            ef.flush()
                            print(f"  [MARK] {label} @ {ms} ms", file=sys.stderr)
                            if label in ("step_abort", "bench_abort"):
                                aborted = True
                                break
                        elif t == MSG_ERROR:
                            err = p[1:].decode(errors="replace") if len(p) > 1 else ""
                            print(f"  [ERROR] {err}", file=sys.stderr)
                            aborted = True
                            break
        except KeyboardInterrupt:
            pass
        finally:
            try:
                self.bench_abort()
            except Exception:
                pass
            self.send(MSG_SET_STREAM, struct.pack("<HH", 0, 0))
            f.close()
            ef.close()
            print(f"pid-steps captured {n} samples -> {csv_path}", file=sys.stderr)

    def run_pid_relay(self, csv_path, target_c=250, hyst_c=3.0, duty_high=500,
                      cycles=5, max_c=320, loop_hz=373, rate=373, events_path=None):
        """Run a docked firmware relay-feedback test to measure Ku/Pu."""
        events_path = events_path or (csv_path + ".events.csv")
        if loop_hz:
            self.set_loop(loop_hz, 160)
        self.bench_dock(True, 160)
        ack = self._start_exp_stream(rate)
        print(f"pid-relay: loop={loop_hz} Hz stream={ack} Hz target={target_c}C "
              f"hyst=+/-{hyst_c:.1f}C duty_hi={duty_high}/1000 cycles={cycles} -> {csv_path}",
              file=sys.stderr)

        fields = ["host_time"] + list(parse_exp(b"\0" * EXP.size).keys())
        f = open(csv_path, "w", newline="")
        writer = csv.DictWriter(f, fieldnames=fields)
        writer.writeheader()
        ef = open(events_path, "w", newline="")
        ew = csv.writer(ef)
        ew.writerow(["host_time", "device_ms", "event"])

        n = 0
        done = False
        try:
            payload = struct.pack("<BHHHBH", CMD_PID_RELAY, int(target_c),
                                  int(round(hyst_c * 10.0)), int(duty_high),
                                  int(cycles), int(max_c))
            self.send(MSG_CMD, payload)
            deadline = time.monotonic() + 135.0
            last_print = 0.0
            while time.monotonic() < deadline and not done:
                for t, p in self._frames(time.monotonic() + 0.05):
                    if t == MSG_EXP_SAMPLE:
                        row = {"host_time": time.time(), **parse_exp(p)}
                        writer.writerow(row)
                        n += 1
                        now = time.monotonic()
                        if now - last_print >= 1.0:
                            print(f"  {row['ms']} ms  raw={row['raw_c_x10']/10:6.1f}C "
                                  f"pwr={row['power_w_x10']/10:5.1f}W duty={row['duty_permille']/10:5.1f}%",
                                  file=sys.stderr)
                            last_print = now
                    elif t == MSG_MARK:
                        ms, label = self._parse_mark(p)
                        ew.writerow([time.time(), ms, label])
                        ef.flush()
                        print(f"  [MARK] {label} @ {ms} ms", file=sys.stderr)
                        if label in ("relay_done", "relay_cap", "relay_err",
                                     "relay_timeout", "bench_abort"):
                            done = True
                            break
                    elif t == MSG_ERROR:
                        err = p[1:].decode(errors="replace") if len(p) > 1 else ""
                        print(f"  [ERROR] {err}", file=sys.stderr)
                        done = True
                        break
        except KeyboardInterrupt:
            pass
        finally:
            try:
                self.bench_abort()
            except Exception:
                pass
            self.send(MSG_SET_STREAM, struct.pack("<HH", 0, 0))
            f.close()
            ef.close()
            print(f"pid-relay captured {n} samples -> {csv_path}", file=sys.stderr)

    def run_cooldown(self, csv_path, stop_c=60.0, rate=20, max_s=300, events_path=None):
        """Record passive docked cooldown (duty=0) until raw_c <= stop_c."""
        events_path = events_path or (csv_path + ".events.csv")
        self.bench_abort()
        ack = self._start_exp_stream(rate)
        print(f"cooldown: stream={ack} Hz until raw <= {stop_c:.1f}C (max {max_s}s) -> {csv_path}",
              file=sys.stderr)

        fields = ["host_time"] + list(parse_exp(b"\0" * EXP.size).keys())
        f = open(csv_path, "w", newline="")
        writer = csv.DictWriter(f, fieldnames=fields)
        writer.writeheader()
        ef = open(events_path, "w", newline="")
        ew = csv.writer(ef)
        ew.writerow(["host_time", "device_ms", "event"])

        n = 0
        below_cnt = 0
        deadline = time.monotonic() + max_s
        last_print = 0.0
        try:
            while time.monotonic() < deadline:
                for t, p in self._frames(time.monotonic() + 0.1):
                    if t == MSG_EXP_SAMPLE:
                        row = {"host_time": time.time(), **parse_exp(p)}
                        writer.writerow(row)
                        n += 1
                        raw_c = row["raw_c_x10"] / 10.0
                        now = time.monotonic()
                        if now - last_print >= 2.0:
                            print(f"  {row['ms']} ms  raw={raw_c:6.1f}C "
                                  f"amb={row['ambient_c_x10']/10:5.1f}C state={row['state']}",
                                  file=sys.stderr)
                            last_print = now
                        if raw_c <= stop_c:
                            below_cnt += 1
                            if below_cnt >= 5:
                                ew.writerow([time.time(), row["ms"], f"cool_{int(stop_c)}c"])
                                ef.flush()
                                return
                        else:
                            below_cnt = 0
        except KeyboardInterrupt:
            pass
        finally:
            self.send(MSG_SET_STREAM, struct.pack("<HH", 0, 0))
            f.close()
            ef.close()
            print(f"cooldown captured {n} samples -> {csv_path}", file=sys.stderr)

    def run_fast_pid(self, csv_path, steps, hold_s=15, kp=30.0, ki=5.0, kd=6.0,
                     tau_d_ms=80, rate=50, dock=True, events_path=None):
        """Run the v1.33 Fast PID (no target ramp, D-on-measurement, clamping AW)."""
        events_path = events_path or (csv_path + ".events.csv")
        total_s = len(steps) * hold_s + 20
        ack = self._start_exp_stream(rate)
        if dock:
            self.bench_dock(True, min(total_s + 20, 300))
        print(f"fast-pid: stream={ack} Hz steps={steps} hold={hold_s}s "
              f"Kp={kp} Ki={ki} Kd={kd} tau_d={tau_d_ms}ms dock={dock} -> {csv_path}",
              file=sys.stderr)

        fields = ["host_time"] + list(parse_exp(b"\0" * EXP.size).keys())
        f = open(csv_path, "w", newline="")
        writer = csv.DictWriter(f, fieldnames=fields)
        writer.writeheader()
        ef = open(events_path, "w", newline="")
        ew = csv.writer(ef)
        ew.writerow(["host_time", "device_ms", "event"])

        n = 0
        aborted = False
        try:
            for set_c in steps:
                if aborted:
                    break
                payload = struct.pack(
                    "<BHHHHHH", CMD_PID_FAST, int(set_c),
                    int(round(kp * 10.0)), int(round(ki * 10.0)),
                    int(round(kd * 10.0)), int(tau_d_ms), int(hold_s + 5),
                )
                self.send(MSG_CMD, payload)
                step_end = time.monotonic() + hold_s
                last_print = 0.0
                while time.monotonic() < step_end and not aborted:
                    for t, p in self._frames(time.monotonic() + 0.05):
                        if t == MSG_EXP_SAMPLE:
                            row = {"host_time": time.time(), **parse_exp(p)}
                            writer.writerow(row)
                            n += 1
                            now = time.monotonic()
                            if now - last_print >= 1.0:
                                print(f"  {row['ms']} ms  set={row['set_c_x10']/10:5.1f}C "
                                      f"raw={row['raw_c_x10']/10:6.1f}C "
                                      f"pwr={row['power_w_x10']/10:5.1f}W duty={row['duty_permille']/10:5.1f}%",
                                      file=sys.stderr)
                                last_print = now
                        elif t == MSG_MARK:
                            ms, label = self._parse_mark(p)
                            ew.writerow([time.time(), ms, label])
                            ef.flush()
                            print(f"  [MARK] {label} @ {ms} ms", file=sys.stderr)
                            if label in ("fast_abort", "bench_abort"):
                                aborted = True
                                break
                        elif t == MSG_ERROR:
                            err = p[1:].decode(errors="replace") if len(p) > 1 else ""
                            print(f"  [ERROR] {err}", file=sys.stderr)
                            aborted = True
                            break
        except KeyboardInterrupt:
            pass
        finally:
            try:
                self.bench_abort()
            except Exception:
                pass
            self.send(MSG_SET_STREAM, struct.pack("<HH", 0, 0))
            f.close()
            ef.close()
            print(f"fast-pid captured {n} samples -> {csv_path}", file=sys.stderr)

    def run_dob_ff(self, csv_path, steps, hold_s=15, c_th=2.60, r_th=40.0,
                   p_max=166, wn=8.0, kp=42.0, rate=50, dock=True, events_path=None):
        """Run the v1.33 2-state Luenberger DOB + Feedforward controller."""
        events_path = events_path or (csv_path + ".events.csv")
        total_s = len(steps) * hold_s + 20
        ack = self._start_exp_stream(rate)
        if dock:
            self.bench_dock(True, min(total_s + 20, 300))
        print(f"dob-ff: stream={ack} Hz steps={steps} hold={hold_s}s "
              f"C_th={c_th} R_th={r_th} Pmax={p_max}W wn={wn} Kp={kp} dock={dock} -> {csv_path}",
              file=sys.stderr)

        fields = ["host_time"] + list(parse_exp(b"\0" * EXP.size).keys())
        f = open(csv_path, "w", newline="")
        writer = csv.DictWriter(f, fieldnames=fields)
        writer.writeheader()
        ef = open(events_path, "w", newline="")
        ew = csv.writer(ef)
        ew.writerow(["host_time", "device_ms", "event"])

        n = 0
        aborted = False
        try:
            for set_c in steps:
                if aborted:
                    break
                payload = struct.pack(
                    "<BHHHHHHH", CMD_PID_DOB, int(set_c),
                    int(round(c_th * 100.0)), int(round(r_th * 10.0)),
                    int(p_max), int(round(wn * 10.0)),
                    int(round(kp * 10.0)), int(hold_s + 5),
                )
                self.send(MSG_CMD, payload)
                step_end = time.monotonic() + hold_s
                last_print = 0.0
                while time.monotonic() < step_end and not aborted:
                    for t, p in self._frames(time.monotonic() + 0.05):
                        if t == MSG_EXP_SAMPLE:
                            row = {"host_time": time.time(), **parse_exp(p)}
                            writer.writerow(row)
                            n += 1
                            now = time.monotonic()
                            if now - last_print >= 1.0:
                                print(f"  {row['ms']} ms  set={row['set_c_x10']/10:5.1f}C "
                                      f"raw={row['raw_c_x10']/10:6.1f}C "
                                      f"pwr={row['power_w_x10']/10:5.1f}W duty={row['duty_permille']/10:5.1f}%",
                                      file=sys.stderr)
                                last_print = now
                        elif t == MSG_MARK:
                            ms, label = self._parse_mark(p)
                            ew.writerow([time.time(), ms, label])
                            ef.flush()
                            print(f"  [MARK] {label} @ {ms} ms", file=sys.stderr)
                            if label in ("dob_abort", "bench_abort"):
                                aborted = True
                                break
                        elif t == MSG_ERROR:
                            err = p[1:].decode(errors="replace") if len(p) > 1 else ""
                            print(f"  [ERROR] {err}", file=sys.stderr)
                            aborted = True
                            break
        except KeyboardInterrupt:
            pass
        finally:
            try:
                self.bench_abort()
            except Exception:
                pass
            self.send(MSG_SET_STREAM, struct.pack("<HH", 0, 0))
            f.close()
            ef.close()
            print(f"dob-ff captured {n} samples -> {csv_path}", file=sys.stderr)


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
    c.add_argument("--control")
    sub.add_parser("abort")
    dk = sub.add_parser("dock")
    dk.add_argument("state", choices=["on", "off"])
    dk.add_argument("--timeout", type=int, default=180)
    pg = sub.add_parser("ping")
    pg.add_argument("--csv", required=True)
    pg.add_argument("--events")
    pg.add_argument("--duty", type=int, default=900)
    pg.add_argument("--pulse-ms", type=int, default=100)
    pg.add_argument("--cool-ms", type=int, default=2000)
    pg.add_argument("--pre-ms", type=int, default=300)
    pg.add_argument("--max-c", type=float, default=65.0)
    pg.add_argument("--loop", type=int, default=373)
    pg.add_argument("--rate", type=int, default=373)
    st = sub.add_parser("steps")
    st.add_argument("--csv", required=True)
    st.add_argument("--events")
    st.add_argument("--setpoints", default="150,250,300,200")
    st.add_argument("--hold", type=int, default=20)
    st.add_argument("--loop", type=int, default=373)
    st.add_argument("--rate", type=int, default=373)
    st.add_argument("--pid", help="Temporary RAM-only PID gains P,I,D (e.g. 25,8,2)")
    rl = sub.add_parser("relay")
    rl.add_argument("--csv", required=True)
    rl.add_argument("--events")
    rl.add_argument("--target", type=int, default=250)
    rl.add_argument("--hyst", type=float, default=3.0)
    rl.add_argument("--duty", type=int, default=500)
    rl.add_argument("--cycles", type=int, default=5)
    rl.add_argument("--max-c", type=int, default=320)
    rl.add_argument("--loop", type=int, default=373)
    rl.add_argument("--rate", type=int, default=373)
    cd = sub.add_parser("cooldown")
    cd.add_argument("--csv", required=True)
    cd.add_argument("--events")
    cd.add_argument("--stop-c", type=float, default=60.0)
    cd.add_argument("--rate", type=int, default=20)
    cd.add_argument("--max-s", type=int, default=300)
    fp = sub.add_parser("fast")
    fp.add_argument("--csv", required=True)
    fp.add_argument("--events")
    fp.add_argument("--setpoints", default="250,310")
    fp.add_argument("--hold", type=int, default=15)
    fp.add_argument("--kp", type=float, default=30.0)
    fp.add_argument("--ki", type=float, default=5.0)
    fp.add_argument("--kd", type=float, default=6.0)
    fp.add_argument("--tau-d", type=int, default=80)
    fp.add_argument("--rate", type=int, default=50)
    fp.add_argument("--no-dock", action="store_true")
    db = sub.add_parser("dob")
    db.add_argument("--csv", required=True)
    db.add_argument("--events")
    db.add_argument("--setpoints", default="250,310")
    db.add_argument("--hold", type=int, default=15)
    db.add_argument("--c-th", type=float, default=2.60)
    db.add_argument("--r-th", type=float, default=40.0)
    db.add_argument("--p-max", type=int, default=166)
    db.add_argument("--wn", type=float, default=8.0)
    db.add_argument("--kp", type=float, default=42.0)
    db.add_argument("--rate", type=int, default=50)
    db.add_argument("--no-dock", action="store_true")
    bs = sub.add_parser("boost", help="Get or set Dynamic / T2 Boost settings on active tool")
    bs.add_argument("--enable", type=int, choices=[0, 1])
    bs.add_argument("--trigger", type=int)
    bs.add_argument("--min", dest="min_c", type=int)
    bs.add_argument("--max", dest="max_c", type=int)
    bs.add_argument("--ratio", type=float)
    bs.add_argument("--no-save", action="store_true")
    cg = sub.add_parser("cfg", help="Read/write arbitrary station/tool/tip config bytes")
    cg.add_argument("action", choices=["read", "write"])
    cg.add_argument("domain", type=int, help="0=sys(0..303), 1=active_preset(0..51), 2=tip_ctrl(0..4)")
    cg.add_argument("offset", type=lambda s: int(s, 0))
    cg.add_argument("value", help="read: byte count; write: hex bytes (e.g. 0b0a0319)")
    cg.add_argument("--save", action="store_true")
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
            link.capture(args.loop, args.rate, args.seconds, args.csv, args.events, args.control)
        elif args.cmd == "abort":
            link.bench_abort()
            print("bench aborted and restored")
        elif args.cmd == "dock":
            link.bench_dock(args.state == "on", args.timeout)
            print(f"dock override {args.state}")
        elif args.cmd == "ping":
            link.run_ping(args.csv, duty=args.duty, pulse_ms=args.pulse_ms,
                          cool_ms=args.cool_ms, max_c=args.max_c, pre_ms=args.pre_ms,
                          loop_hz=args.loop, rate=args.rate, events_path=args.events)
        elif args.cmd == "steps":
            pts = [int(x.strip()) for x in args.setpoints.split(",") if x.strip()]
            pid = tuple(float(x.strip()) for x in args.pid.split(",")) if args.pid else None
            link.run_pid_steps(args.csv, pts, hold_s=args.hold, loop_hz=args.loop,
                               rate=args.rate, events_path=args.events, pid=pid)
        elif args.cmd == "relay":
            link.run_pid_relay(args.csv, target_c=args.target, hyst_c=args.hyst,
                               duty_high=args.duty, cycles=args.cycles, max_c=args.max_c,
                               loop_hz=args.loop, rate=args.rate, events_path=args.events)
        elif args.cmd == "cooldown":
            link.run_cooldown(args.csv, stop_c=args.stop_c, rate=args.rate,
                              max_s=args.max_s, events_path=args.events)
        elif args.cmd == "fast":
            pts = [int(x.strip()) for x in args.setpoints.split(",") if x.strip()]
            link.run_fast_pid(args.csv, pts, hold_s=args.hold, kp=args.kp,
                              ki=args.ki, kd=args.kd, tau_d_ms=args.tau_d,
                              rate=args.rate, dock=not args.no_dock,
                              events_path=args.events)
        elif args.cmd == "dob":
            pts = [int(x.strip()) for x in args.setpoints.split(",") if x.strip()]
            link.run_dob_ff(args.csv, pts, hold_s=args.hold, c_th=args.c_th,
                            r_th=args.r_th, p_max=args.p_max, wn=args.wn,
                            kp=args.kp, rate=args.rate, dock=not args.no_dock,
                            events_path=args.events)
        elif args.cmd == "boost":
            if all(v is None for v in (args.enable, args.trigger, args.min_c, args.max_c, args.ratio)):
                print(link.get_boost())
            else:
                print(link.set_boost(enable=args.enable, trigger_w=args.trigger,
                                     min_c=args.min_c, max_c=args.max_c,
                                     ratio=args.ratio, save=not args.no_save))
        elif args.cmd == "cfg":
            if args.action == "read":
                data = link.cfg_read(args.domain, args.offset, int(args.value, 0))
                print(data.hex())
            else:
                data = bytes.fromhex(args.value)
                link.cfg_write(args.domain, args.offset, data, save=args.save)
                print(f"wrote {len(data)} bytes to domain={args.domain} off={args.offset:#x} save={args.save}")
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
