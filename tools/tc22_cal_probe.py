#!/usr/bin/env python3
"""Dual-USB TC22 + ESP32-C3 (MAX31856 + Hakko 191-212) Tip Calibration & R_tip Tool.

Auto-detects both devices via /dev/serial/by-id/:
  - TC22 Soldering Station (usb-TC22_USB_Debug*)
  - ESP32-C3 Calibrator    (usb-Espressif*)

Subcommands:
  monitor              Live 5 Hz side-by-side readout (T1, T2, dT=T1-T2, Power, Fault)
  tips                 List all saved TC22 tip profiles (with offset_c and r_tip_cpw)
  set-tip              Write per-tip temp_offset_c / r_tip_cpw / boost_en to TC22 flash
  offset               Measure steady-state T1 - T2 while touching 191-212 and optionally save
  rtip                 Measure idle vs loaded (T1 - T2) / dP to compute exact R_tip (C/W)

Probe backends (--probe-backend):
  serial               ESP32-C3 + MAX31856 NDJSON over the calibrator port (default)
  dmm-cli              dmm-tools `dmm-cli read --format json` stream (multimeter as T2 source)
"""

import argparse
import glob
import json
import os
import shlex
import struct
import subprocess
import sys
import threading
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import tc22_usb  # noqa: E402

try:
    import serial
except ImportError:
    serial = None

TIP_NAMES = [
    "Knife", "Chisel", "Conical", "HeatSet", "Bevel", "K-Mini",
    "Bent", "Hoof", "Blade", "Micro", "Custom 1", "Custom 2",
]
TIP_CUSTOM_NAME_MAX = 11
# tip_profile_t (56 bytes): BBBb ff HH fffff HHH H 12s
TIP_PROFILE_FMT = "<BBBbffHHfffffHHHH12s"
TIP_PROFILE_SIZE = struct.calcsize(TIP_PROFILE_FMT)


def find_port(pattern: str, fallback: str = None) -> str:
    matches = sorted(glob.glob(f"/dev/serial/by-id/{pattern}"))
    if matches:
        return os.path.realpath(matches[0])
    if fallback and os.path.exists(fallback):
        return fallback
    raise RuntimeError(f"Could not find USB serial device matching {pattern}")


class CalProbe:
    """Client for the ESP32-C3 SuperMini + MAX31856 NDJSON calibrator."""

    def __init__(self, port: str, rate_ms: int = 200):
        if serial is None:
            raise RuntimeError("pyserial is required (pip install pyserial)")
        self.ser = serial.Serial(port, 115200, timeout=1.0)
        self.ser.dtr = True
        self.ser.rts = False
        time.sleep(0.15)
        self.ser.reset_input_buffer()
        self.send(f"RATE {rate_ms}")
        self.send("STREAM 1")

    def send(self, cmd: str):
        self.ser.write((cmd.strip() + "\n").encode("ascii"))

    def read_data(self, timeout: float = 1.5) -> dict:
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            raw = self.ser.readline().decode("utf-8", errors="replace").strip()
            if not raw.startswith("{"):
                continue
            try:
                msg = json.loads(raw)
            except json.JSONDecodeError:
                continue
            if msg.get("type") == "data":
                return msg
        raise TimeoutError("Timed out waiting for calibrator data packet")

    def first_reading(self, timeout: float = None) -> dict:
        """Block until the calibrator stream has delivered one data packet.

        The serial link connects instantly, so this just confirms the
        STREAM is live. Same shape as read_data(); no extra messaging.
        """
        return self.read_data(timeout=timeout if timeout is not None else 1.5)

    def close(self):
        try:
            self.ser.close()
        except Exception:
            pass


class DmmCliProbe:
    """Temperature probe backed by dmm-tools `dmm-cli read --format json`.

    dmm-tools JSON is NDJSON: one measurement object per line, e.g.
    {"timestamp", "mode": "°C", "value": 343.0, "unit": "°C",
     "range": "-40~1000°C", "flags": {...}, ...}

    read_data() returns the measurement object itself with "tc_c" added:
    the numeric "value" field (None when the meter overloads).

    dmm-cli's stderr is captured but not shown live; on a non-zero exit
    the last lines are appended to the TimeoutError message.
    """

    def __init__(self, dmm_cli: str = "dmm-cli", global_args: list = None,
                 read_args: list = None, interval_ms: int = 0,
                 timeout: float = 30.0):
        # global_args: flags for dmm-cli itself (before the subcommand),
        #   e.g. ["--device", "ut60bt"].
        # read_args: extra flags for the `read` subcommand,
        #   e.g. ["--no-bluetooth"].
        cmd = [dmm_cli]
        if global_args:
            cmd += list(global_args)
        cmd += ["read", "--format", "json"]
        if read_args:
            cmd += list(read_args)
        if interval_ms:
            cmd += ["--interval-ms", str(interval_ms)]
        self.cmd = cmd
        self._timeout = timeout
        # start_new_session: dmm-cli gets its own process group so it can't
        # grab the controlling terminal (some builds write warnings to
        # /dev/tty even with stderr redirected). Also means Ctrl+C only
        # interrupts us, and we tear dmm-cli down in close().
        self._proc = subprocess.Popen(cmd, stdout=subprocess.PIPE,
                                      stderr=subprocess.PIPE,
                                      stdin=subprocess.DEVNULL,
                                      start_new_session=True,
                                      text=True, bufsize=1)
        # Drain stderr in a daemon thread so the PIPE never fills up and
        # blocks dmm-cli. Accumulated text is attached to error messages.
        self._stderr_chunks: list = []

        def _drain_stderr():
            for line in self._proc.stderr:
                self._stderr_chunks.append(line)

        self._stderr_thread = threading.Thread(target=_drain_stderr, daemon=True)
        self._stderr_thread.start()

    def _stderr_tail(self, max_lines: int = 20) -> str:
        lines = [l.rstrip("\n") for l in self._stderr_chunks]
        return "\n".join(lines[-max_lines:]) if lines else ""

    def read_data(self, timeout: float = None) -> dict:
        deadline = time.monotonic() + (self._timeout if timeout is None else self._timeout)
        while time.monotonic() < deadline:
            line = self._proc.stdout.readline()
            if not line:
                rc = self._proc.poll()
                msg = (f"dmm-cli exited (rc={rc}) before a reading was available; "
                       f"cmd: {shlex.join(self.cmd)}")
                if rc not in (None, 0):
                    tail = self._stderr_tail()
                    if tail:
                        msg += "\n--- dmm-cli stderr (last lines) ---\n" + tail + "\n--------------------------------------"
                raise TimeoutError(msg)
            raw = line.strip()
            if not raw:
                continue
            try:
                msg = json.loads(raw)
            except json.JSONDecodeError:
                continue
            # Measurement lines carry "mode"; skip _metadata and any non-data lines
            if not isinstance(msg, dict) or "mode" not in msg:
                continue
            out = dict(msg)
            out["tc_c"] = msg.get("value")
            return out
        raise TimeoutError(f"Timed out waiting for dmm-cli JSON reading (cmd: {shlex.join(self.cmd)})")

    def first_reading(self, timeout: float = None) -> dict:
        """Block until dmm-cli has connected and delivered at least one reading.

        A Bluetooth DMM can take some time to pair, so print a hint to stderr
        before waiting. Returns the first measurement dict (same shape as
        read_data()).
        """
        print("Connecting to multimeter via dmm-cli… (can take some time)",
              file=sys.stderr)
        return self.read_data(timeout=timeout)

    def close(self):
        try:
            self._proc.stdout.close()
            self._proc.terminate()
            self._proc.wait(timeout=2)
        except Exception:
            try:
                self._proc.kill()
            except Exception:
                pass


def read_tip_profile(link: tc22_usb.Link, slot: int) -> dict:
    raw = link.cfg_read(3, slot << 8, TIP_PROFILE_SIZE)
    vals = struct.unpack(TIP_PROFILE_FMT, raw)
    cname = vals[17].split(b"\x00", 1)[0].decode("ascii", errors="replace").strip()
    base_name = TIP_NAMES[vals[1]] if vals[1] < len(TIP_NAMES) else f"#{vals[1]}"
    return {
        "slot": slot,
        "valid": vals[0],
        "name": cname if cname else base_name,
        "custom_name": cname,
        "boost_en": vals[2],
        "temp_offset_c": vals[3],
        "r_ba": vals[4],
        "r_ca": vals[5],
        "tip_mohm": vals[6],
        "p_max_w": vals[7],
        "c_th": vals[8],
        "r_th": vals[9],
        "kp": vals[10],
        "tau_cool_s": vals[11],
        "r_tip_cpw": vals[12],
        "presets": [vals[13], vals[14], vals[15]],
    }


def encode_tip_name(text: str):
    """Return (name_idx, custom_name_bytes, display_name) for a tip label.

    Known names map to their TIP_NAMES index with an empty custom_name;
    anything else is stored in the 12-byte custom_name field under index 10.
    """
    clean = "".join(ch for ch in text.strip() if 32 <= ord(ch) < 127)[:TIP_CUSTOM_NAME_MAX]
    if clean in TIP_NAMES:
        return TIP_NAMES.index(clean), b"\x00" * 12, clean
    raw = clean.encode("ascii") + b"\x00" * (12 - len(clean))
    return 10, raw, clean


def write_tip_fields(link: tc22_usb.Link, slot: int,
                     offset_c=None, r_tip_cpw=None, boost_en=None, presets=None, name=None, save: bool = True):
    if name is not None:
        name_idx, cname_bytes, _ = encode_tip_name(name)
        link.cfg_write(3, (slot << 8) | 1, struct.pack("<B", name_idx), save=False)
        if cname_bytes:
            link.cfg_write(3, (slot << 8) | 44, cname_bytes, save=False)
    if boost_en is not None:
        link.cfg_write(3, (slot << 8) | 2, struct.pack("<B", 1 if boost_en else 0), save=False)
    if offset_c is not None:
        off_i = max(-80, min(80, int(round(offset_c))))
        link.cfg_write(3, (slot << 8) | 3, struct.pack("<b", off_i), save=False)
    # r_tip_cpw is a float at byte offset 32; presets[3] at 36; pad_end at 42; custom_name at 44
    if r_tip_cpw is not None:
        rt = max(0.0, min(5.0, float(r_tip_cpw)))
        link.cfg_write(3, (slot << 8) | 32, struct.pack("<f", rt), save=False)
    if presets is not None:
        assert len(presets) == 3
        link.cfg_write(3, (slot << 8) | 36, struct.pack("<HHH", *[int(x) for x in presets]), save=False)
    if save:
        link.cfg_write(2, 0, link.cfg_read(2, 0, 1), save=True)


def cmd_tips(link: tc22_usb.Link):
    hdr = link.cfg_read(2, 0, 5)
    auto_id, manual, n_valid, active, detected = hdr[0], hdr[1], hdr[2], struct.unpack("<b", hdr[3:4])[0], struct.unpack("<b", hdr[4:5])[0]
    print(f"Auto-ID={'ON' if auto_id else 'OFF'}  Control={'Auto' if manual==0xFF else ('Stock' if manual==0xFE else f'Slot {manual+1}')}  Active={active+1 if active>=0 else 'Stock PID'}  Detected={detected+1 if detected>=0 else 'None'}  Saved={n_valid}")
    for i in range(n_valid):
        p = read_tip_profile(link, i)
        pr = "/".join(str(x) for x in p["presets"]) if p["presets"][0] else "default"
        print(f"  #{i+1:2d} {p['name']:<9s} C={p['c_th']:4.2f} R={p['r_th']:4.1f} P={p['p_max_w']:3d}W Kp={p['kp']:4.1f} "
              f"tau={p['tau_cool_s']:5.1f}s  Off={p['temp_offset_c']:+3d}C  Presets={pr}  Boost={'ON' if p['boost_en'] else 'OFF'}")


def cmd_monitor(link: tc22_usb.Link, probe: CalProbe, seconds: float):
    probe.first_reading()
    print(f"{'t(s)':>5s} | {'TC22 Set':>8s} {'TC22 T1':>8s} {'TC22 Pwr':>8s} | {'Probe T2':>8s} {'dT(T1-T2)':>9s} {'Fault':>8s}")
    print("-" * 70)
    t0 = time.monotonic()
    while seconds <= 0 or (time.monotonic() - t0) < seconds:
        d = probe.read_data()
        s = link.snapshot()
        t1 = s["live_c_x10"] / 10.0
        tset = s["set_c_x10"] / 10.0
        pwr = s["power_w_x10"] / 10.0
        t2 = d.get("tc_c")
        dt = (t1 - t2) if t2 is not None else float("nan")
        t2_s = f"{t2:7.2f}C" if t2 is not None else "   FAULT"
        dt_s = f"{dt:+8.2f}C" if t2 is not None else "      ---"
        print(f"{time.monotonic()-t0:5.1f} | {tset:7.1f}C {t1:7.1f}C {pwr:7.1f}W | {t2_s} {dt_s} {d.get('fault_str','?'):>8s}")


def cmd_offset(link: tc22_usb.Link, probe: CalProbe, slot: int, window_s: float, apply: bool):
    p = read_tip_profile(link, slot)
    cur_off = p["temp_offset_c"]
    print(f"Measuring steady-state tip offset for Slot #{slot+1} ({p['name']}, current offset={cur_off:+d} C).")
    first = probe.first_reading()
    t2_first = first.get("tc_c")
    t2_first_s = f"{t2_first:.1f}°C" if t2_first is not None else "no reading"
    print(f"Probe live, first T2 = {t2_first_s}.")
    print("Touch the wetted tip cleanly to the 191-212 star wire and hold steady...")
    samples = []
    t0 = time.monotonic()
    while len(samples) < int(window_s * 5):
        d = probe.read_data()
        s = link.snapshot()
        t1 = s["live_c_x10"] / 10.0
        t2 = d.get("tc_c")
        if t2 is None or d.get("fault", 0) != 0:
            print(f"  [wait] probe fault: {d.get('fault_str')}")
            samples.clear()
            continue
        if t2 < 100.0 or t1 < 100.0:
            print(f"  [wait] T1={t1:.1f}C T2={t2:.1f}C (waiting for hot contact >100C)")
            samples.clear()
            continue
        samples.append((t1, t2, s["power_w_x10"] / 10.0))
        if len(samples) >= 5:
            recent = [x[1] for x in samples[-5:]]
            if max(recent) - min(recent) > 1.5:
                samples = samples[-3:]
        print(f"  [{len(samples):2d}/{int(window_s*5)}] T1={t1:5.1f}C  T2={t2:6.2f}C  dT(T1-T2)={t1-t2:+6.2f}C  P={s['power_w_x10']/10.0:4.1f}W")
        if time.monotonic() - t0 > 60.0:
            raise TimeoutError("Timed out waiting for stable contact")

    mean_t1 = sum(x[0] for x in samples) / len(samples)
    mean_t2 = sum(x[1] for x in samples) / len(samples)
    # Stock combine: T_disp = T_core - offset_c -> new_offset = cur_off + (T1_disp - T2_true)
    new_off = int(round(cur_off + (mean_t1 - mean_t2)))
    print(f"\nResult: mean T1={mean_t1:.2f}C, mean T2={mean_t2:.2f}C, err={mean_t1-mean_t2:+.2f}C -> recommended temp_offset_c = {new_off:+d} C")
    if apply:
        write_tip_fields(link, slot, offset_c=new_off, save=True)
        print(f"Saved temp_offset_c={new_off:+d} C to Slot #{slot+1} ({p['name']}) in TC22 flash!")


def cmd_backup(link: tc22_usb.Link, path: str):
    hdr = link.cfg_read(2, 0, 5)
    n = hdr[2]
    out = {"auto_id_en": hdr[0], "manual_idx": hdr[1], "profiles": []}
    for i in range(n):
        raw = link.cfg_read(3, i << 8, TIP_PROFILE_SIZE)
        p = read_tip_profile(link, i)
        p["raw_hex"] = raw.hex()
        out["profiles"].append(p)
    Path(path).write_text(json.dumps(out, indent=2))
    print(f"Backed up {n} tip profiles -> {path}")


def cmd_restore(link: tc22_usb.Link, path: str):
    data = json.loads(Path(path).read_text())
    profs = data.get("profiles", [])
    for i, p in enumerate(profs):
        raw = bytes.fromhex(p["raw_hex"])
        if len(raw) in (36, 48):
            raw = raw + b"\x00" * (TIP_PROFILE_SIZE - len(raw))
        assert len(raw) == TIP_PROFILE_SIZE
        link.cfg_write(3, i << 8, raw, save=False)
    link.cfg_write(2, 0, bytes([data.get("auto_id_en", 1), data.get("manual_idx", 0xFF)]), save=True)
    print(f"Restored {len(profs)} tip profiles from {path} to TC22 flash!")
    cmd_tips(link)


def main():
    ap = argparse.ArgumentParser(description="Dual-USB TC22 + 191-212 Calibrator Tool")
    ap.add_argument("--tc22", help="TC22 serial port (auto-detected if omitted)")
    ap.add_argument("--probe", help="ESP32-C3 calibrator port (auto-detected if omitted, for --probe-backend serial)")
    ap.add_argument("--probe-backend", choices=["serial", "dmm-cli"], default="serial",
                    help="Temperature probe source: serial (ESP32-C3 NDJSON) or dmm-cli (dmm-tools JSON stream)")
    ap.add_argument("--dmm-cli", default="dmm-cli", help="Path to dmm-cli executable (for --probe-backend dmm-cli)")
    ap.add_argument("--dmm-args", help="Global dmm-cli flags (before the subcommand), shell-quoted (e.g. \"--device ut60bt\")")
    ap.add_argument("--dmm-read-args", help="Extra flags for the `read` subcommand, shell-quoted (e.g. \"--no-bluetooth\")")
    ap.add_argument("--dmm-interval-ms", type=int, default=0, help="dmm-cli --interval-ms (0 = meter's native pace)")
    sub = ap.add_subparsers(dest="cmd", required=True)

    sub.add_parser("tips", help="List saved TC22 tip profiles")
    m = sub.add_parser("monitor", help="Live side-by-side T1/T2/dT/Power monitor")
    m.add_argument("--seconds", type=float, default=0.0, help="Duration (0=until Ctrl+C)")

    st = sub.add_parser("set-tip", help="Write per-tip offset / R_tip / boost to TC22 flash")
    st.add_argument("--slot", type=int, required=True, help="1-based slot number (1..32)")
    st.add_argument("--offset", type=int, help="Per-tip temp_offset_c (-80..+80 C)")
    st.add_argument("--rtip", type=float, help="Per-tip R_tip in C/W (e.g. 0.40)")
    st.add_argument("--boost", type=int, choices=[0, 1], help="Per-tip T2 Boost enable (0/1)")
    st.add_argument("--name", help="Tip name (one of " + ", ".join(TIP_NAMES) + ", or custom <=11 chars)")
    st.add_argument("--presets", help="Per-tip Quick Presets (e.g. 200,220,240 or 0,0,0 for default)")

    of = sub.add_parser("offset", help="Measure steady-state tip offset with 191-212 probe")
    of.add_argument("--slot", type=int, required=True, help="1-based slot number (1..32)")
    of.add_argument("--window", type=float, default=3.0, help="Stable window seconds")
    of.add_argument("--apply", action="store_true", help="Save measured offset to TC22 flash")

    bk = sub.add_parser("backup", help="Backup all saved tip profiles to JSON")
    bk.add_argument("path", default="reference/user_tip_profiles.json", nargs="?")
    rs = sub.add_parser("restore", help="Restore tip profiles from JSON backup to TC22 flash")
    rs.add_argument("path", default="reference/user_tip_profiles.json", nargs="?")

    args = ap.parse_args()
    tc22_port = args.tc22 or find_port("usb-TC22*", "/dev/ttyACM1")
    link = tc22_usb.Link(tc22_port)
    link.hello()
    probe = None
    try:
        if args.cmd == "tips":
            cmd_tips(link)
        elif args.cmd == "backup":
            cmd_backup(link, args.path)
        elif args.cmd == "restore":
            cmd_restore(link, args.path)
        elif args.cmd == "set-tip":
            prs = [int(x.strip()) for x in args.presets.split(",")] if args.presets else None
            write_tip_fields(link, args.slot - 1, offset_c=args.offset,
                             r_tip_cpw=args.rtip, boost_en=args.boost, presets=prs, name=args.name, save=True)
            cmd_tips(link)
        else:
            if args.probe_backend == "dmm-cli":
                global_args = shlex.split(args.dmm_args) if args.dmm_args else None
                read_args = shlex.split(args.dmm_read_args) if args.dmm_read_args else None
                probe = DmmCliProbe(dmm_cli=args.dmm_cli, global_args=global_args,
                                    read_args=read_args,
                                    interval_ms=args.dmm_interval_ms)
            else:
                probe_port = args.probe or find_port("usb-Espressif*", "/dev/ttyACM0")
                probe = CalProbe(probe_port, rate_ms=200)
            if args.cmd == "monitor":
                cmd_monitor(link, probe, args.seconds)
            elif args.cmd == "offset":
                cmd_offset(link, probe, args.slot - 1, args.window, args.apply)
    finally:
        link.close()
        if probe is not None:
            probe.close()


if __name__ == "__main__":
    main()
