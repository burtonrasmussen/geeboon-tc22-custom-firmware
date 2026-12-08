#!/usr/bin/env python3
"""TC22 Studio — Desktop Tkinter UI for Geeboon TC22 (v1.33).

Features:
  - Live telemetry readout bar (Temp, Setpoint, Power, Duty, Vin, State, Active Tip)
  - Tab 1: Live Monitor — real-time Temperature (°C) & Power (W) curves + CSV export
  - Tab 2: Tip Profiles & Docked Tuning — view/edit/delete/backup/restore all 32 tip
           profiles (Offset, Quick Presets 1..3, per-tip T2 Boost, R_tip), plus
           one-click Docked Tip Tuning with live & resulting Temp/Power curves!
  - Tab 3: Station & Tool Settings — edit every TC22 station & active-tool setting
           in one clean form and save to flash over USB.

Run:
    python3 tools/tc22_studio.py
"""

import csv
import glob
import hashlib
import json
import math
import os
import queue
import re
import shutil
import statistics
import struct
import subprocess
import sys
import tempfile
import threading
import time
from collections import deque
from pathlib import Path
import tkinter as tk
from tkinter import ttk, messagebox, filedialog

import matplotlib
matplotlib.use("TkAgg")
from matplotlib.figure import Figure
from matplotlib.backends.backend_tkagg import FigureCanvasTkAgg

sys.path.insert(0, str(Path(__file__).resolve().parent))
import tc22_usb  # noqa: E402
import tc22_cal_probe as tcp  # noqa: E402

STATE_NAMES = {0: "RUN", 1: "SLEEP", 2: "STANDBY", 3: "SCALD LOCK / OFF"}
TOOL_NAMES  = {0: "T12", 1: "C245", 2: "C210", 3: "C470", 4: "C115"}


def list_tc22_ports():
    ports = []
    if sys.platform == "win32":
        try:
            from serial.tools import list_ports
            preferred, others = [], []
            for p in sorted(list_ports.comports(), key=lambda x: x.device):
                desc = f"{p.description or ''} {p.manufacturer or ''} {p.product or ''} {p.hwid or ''}".upper()
                if "TC22" in desc or "0484:5740" in desc or "VID:PID=0484:5740" in desc:
                    preferred.append(p.device)
                else:
                    others.append(p.device)
            return preferred + others
        except Exception:
            return []
    for p in sorted(glob.glob("/dev/serial/by-id/usb-TC22*")):
        ports.append(os.path.realpath(p))
    for p in sorted(glob.glob("/dev/ttyACM*")):
        if p not in ports:
            ports.append(p)
    return ports


def sanitize_83_name(name: str) -> str:
    raw = os.path.basename(name.strip()).upper()
    if "." in raw:
        stem, ext = raw.rsplit(".", 1)
    else:
        stem, ext = raw, "BIN"
    stem = re.sub(r"[^A-Z0-9_]", "_", stem)[:8] or "TC22_FW"
    ext = re.sub(r"[^A-Z0-9]", "", ext)[:3] or "BIN"
    return f"{stem}.{ext}"


def validate_firmware_bin(path_str: str):
    p = Path(path_str)
    if not p.is_file():
        return False, "File not found", ""
    data = p.read_bytes()
    size = len(data)
    if size < 65536 or size > 480000:
        return False, f"Unexpected size ({size:,} B; expected 64 KiB .. 468 KiB)", ""
    sp, reset = struct.unpack_from("<II", data, 0)
    if not (0x20000000 <= sp <= 0x20010000 and (sp & 3) == 0):
        return False, f"Invalid initial SP 0x{sp:08X} (expected 0x20000000..0x20010000)", ""
    if not (0x0800C000 <= reset < 0x08080000 and (reset & 1) == 1):
        return False, f"Invalid Reset_Handler 0x{reset:08X} (expected app flash 0x0800C000..0x0807FFFF, Thumb)", ""
    sha = hashlib.sha256(data).hexdigest()
    return True, f"Valid TC22 app image ({size:,} B, SP=0x{sp:08X}, Reset=0x{reset:08X})", sha


def detect_bootloader_target():
    """Return {'os': ..., 'target': ..., 'label': ..., 'mountpoint': ...} or None."""
    if sys.platform.startswith("linux"):
        try:
            out = subprocess.check_output(
                ["lsblk", "-pnro", "NAME,LABEL,MODEL"],
                text=True, stderr=subprocess.DEVNULL, timeout=3,
            )
        except Exception:
            return None
        for line in out.splitlines():
            if re.search(r"GEEBOON-MSD|Upgrade(\\x20| )Tool", line):
                dev = line.split()[0]
                mp = ""
                try:
                    mp = subprocess.check_output(
                        ["lsblk", "-nro", "MOUNTPOINT", dev],
                        text=True, stderr=subprocess.DEVNULL, timeout=2,
                    ).strip().splitlines()[0]
                except Exception:
                    mp = ""
                return {"os": "linux", "target": dev, "label": "GEEBOON-MSD", "mountpoint": mp}
        return None
    if sys.platform == "win32":
        import ctypes
        k32 = ctypes.windll.kernel32
        buf = ctypes.create_unicode_buffer(256)
        n = k32.GetLogicalDriveStringsW(255, buf)
        drives = buf.value[:n].split("\x00")
        for d in drives:
            if not d:
                continue
            if k32.GetDriveTypeW(d) != 2:  # DRIVE_REMOVABLE
                continue
            vol = ctypes.create_unicode_buffer(64)
            fs = ctypes.create_unicode_buffer(32)
            ok = k32.GetVolumeInformationW(d, vol, 64, None, None, None, fs, 32)
            if ok and vol.value.upper() in ("GEEBOON-MSD", "UPGRADE TOOL"):
                return {"os": "windows", "target": d, "label": vol.value, "mountpoint": d}
        return None
    return None


class TC22Studio(tk.Tk):
    def __init__(self):
        super().__init__()
        self.title("TC22 Studio — Soldering Station Control & Tip Tuner")
        self.geometry("1120x740")
        self.minsize(980, 640)

        self.link = None
        self.lock = threading.Lock()
        self.connected = False
        self.poll_running = False
        self.tuning_active = False
        self.tune_abort_evt = threading.Event()
        self.ui_q = queue.Queue()

        # Live monitor buffers (last 600 samples @ 5 Hz = 2 min)
        self.mon_paused = False
        self.mon_t = deque(maxlen=600)
        self.mon_temp = deque(maxlen=600)
        self.mon_set = deque(maxlen=600)
        self.mon_pwr = deque(maxlen=600)
        self.mon_t0 = time.monotonic()

        # Tuning result cache
        self.last_tune_profile = None
        self.last_tune_trace = None
        self.profiles_cache = []

        self._build_ui()
        self._refresh_ports()
        self.after(80, self._drain_queue)
        self.protocol("WM_DELETE_WINDOW", self._on_close)

    # ------------------------------------------------------------------ #
    # UI Construction                                                    #
    # ------------------------------------------------------------------ #
    def _build_ui(self):
        style = ttk.Style(self)
        try:
            style.theme_use("clam")
        except Exception:
            pass
        style.configure("Big.TLabel", font=("Sans", 15, "bold"))
        style.configure("Hdr.TLabel", font=("Sans", 10, "bold"))

        # Top connection & status bar
        top = ttk.Frame(self, padding=(8, 6))
        top.pack(fill="x")

        ttk.Label(top, text="Port:").pack(side="left")
        self.port_var = tk.StringVar()
        self.port_cb = ttk.Combobox(top, textvariable=self.port_var, width=16)
        self.port_cb.pack(side="left", padx=(4, 4))
        ttk.Button(top, text="↻", width=3, command=self._refresh_ports).pack(side="left")
        self.conn_btn = ttk.Button(top, text="Connect", command=self._toggle_connect)
        self.conn_btn.pack(side="left", padx=(6, 12))

        self.lbl_temp  = ttk.Label(top, text="---.- °C", style="Big.TLabel", foreground="#c62828")
        self.lbl_temp.pack(side="left", padx=8)
        self.lbl_set   = ttk.Label(top, text="Set: --- °C", font=("Sans", 11))
        self.lbl_set.pack(side="left", padx=8)
        self.lbl_pwr   = ttk.Label(top, text="---.- W (---%)", font=("Sans", 11), foreground="#2e7d32")
        self.lbl_pwr.pack(side="left", padx=8)
        self.lbl_vin   = ttk.Label(top, text="--.- V", font=("Sans", 10))
        self.lbl_vin.pack(side="left", padx=8)
        self.lbl_state = ttk.Label(top, text="DISCONNECTED", font=("Sans", 10, "bold"))
        self.lbl_state.pack(side="left", padx=10)
        self.lbl_tip   = ttk.Label(top, text="Tip: ---", font=("Sans", 10, "bold"), foreground="#00838f")
        self.lbl_tip.pack(side="left", padx=8)

        ttk.Button(top, text="Bootloader", command=self._reboot_boot).pack(side="right", padx=4)

        # Notebook tabs
        self.nb = ttk.Notebook(self)
        self.nb.pack(fill="both", expand=True, padx=8, pady=(0, 8))

        self._build_tab_monitor()
        self._build_tab_tips()
        self._build_tab_settings()
        self._build_tab_flash()

    def _build_tab_monitor(self):
        tab = ttk.Frame(self.nb, padding=8)
        self.nb.add(tab, text="  Live Monitor  ")

        ctrl = ttk.Frame(tab)
        ctrl.pack(fill="x", pady=(0, 6))
        self.pause_btn = ttk.Button(ctrl, text="Pause", command=self._toggle_pause)
        self.pause_btn.pack(side="left", padx=4)
        ttk.Button(ctrl, text="Clear", command=self._clear_monitor).pack(side="left", padx=4)
        ttk.Button(ctrl, text="Export CSV", command=self._export_monitor_csv).pack(side="left", padx=4)

        self.mon_fig = Figure(figsize=(9, 5), dpi=100)
        self.mon_ax1 = self.mon_fig.add_subplot(211)
        self.mon_ax2 = self.mon_fig.add_subplot(212, sharex=self.mon_ax1)
        self.mon_ax1.set_ylabel("Temp (°C)")
        self.mon_ax1.grid(True, alpha=0.3)
        self.mon_ax2.set_ylabel("Power (W)")
        self.mon_ax2.set_xlabel("Time (s)")
        self.mon_ax2.grid(True, alpha=0.3)
        (self.line_temp,) = self.mon_ax1.plot([], [], color="#d32f2f", lw=1.8, label="Tip Temp")
        (self.line_set,)  = self.mon_ax1.plot([], [], color="#546e7a", ls="--", lw=1.1, label="Setpoint")
        (self.line_pwr,)  = self.mon_ax2.plot([], [], color="#2e7d32", lw=1.5, label="Power (W)")
        self.mon_ax1.legend(loc="upper left", fontsize=8)
        self.mon_ax2.legend(loc="upper left", fontsize=8)
        self.mon_fig.tight_layout()

        self.mon_canvas = FigureCanvasTkAgg(self.mon_fig, master=tab)
        self.mon_canvas.get_tk_widget().pack(fill="both", expand=True)

    def _build_tab_tips(self):
        tab = ttk.Frame(self.nb, padding=8)
        self.nb.add(tab, text="  Tip Profiles & Tuning  ")

        # Top control bar for global Auto-ID / Control Mode + Backup/Restore
        bar = ttk.Frame(tab)
        bar.pack(fill="x", pady=(0, 6))
        self.auto_id_var = tk.BooleanVar(value=True)
        ttk.Checkbutton(bar, text="Auto-ID Enabled", variable=self.auto_id_var,
                        command=self._apply_tip_global).pack(side="left", padx=4)
        ttk.Label(bar, text="Control Mode:").pack(side="left", padx=(12, 4))
        self.ctrl_mode_var = tk.StringVar(value="Auto")
        self.ctrl_mode_cb = ttk.Combobox(bar, textvariable=self.ctrl_mode_var, width=16, state="readonly")
        self.ctrl_mode_cb.pack(side="left", padx=4)
        ttk.Button(bar, text="Apply Mode", command=self._apply_tip_global).pack(side="left", padx=4)
        ttk.Button(bar, text="Refresh", command=self._refresh_tips).pack(side="left", padx=8)
        ttk.Button(bar, text="Backup JSON", command=self._backup_tips).pack(side="right", padx=4)
        ttk.Button(bar, text="Restore JSON", command=self._restore_tips).pack(side="right", padx=4)

        # Split pane: left = profiles table + editor, right = Docked Tip Tuner + resulting curves
        pane = ttk.PanedWindow(tab, orient="horizontal")
        pane.pack(fill="both", expand=True)

        left = ttk.Frame(pane, padding=(0, 0, 6, 0))
        right = ttk.Frame(pane, padding=(6, 0, 0, 0))
        pane.add(left, weight=5)
        pane.add(right, weight=6)

        # Profiles Treeview
        cols = ("slot", "name", "c_th", "r_th", "p_max", "kp", "tau", "mohm", "off", "presets", "boost")
        self.tree = ttk.Treeview(left, columns=cols, show="headings", height=10)
        hdrs = [("#", 28), ("Name", 72), ("C_th", 46), ("R_th", 46), ("Pmax", 46), ("Kp", 44),
                ("tau", 48), ("mOhm", 52), ("Off", 42), ("Presets", 92), ("Boost", 46)]
        for (c, (txt, w)) in zip(cols, hdrs):
            self.tree.heading(c, text=txt)
            self.tree.column(c, width=w, anchor="center")
        self.tree.pack(fill="both", expand=True)
        self.tree.bind("<<TreeviewSelect>>", self._on_tip_select)

        # Selected tip editor
        ed = ttk.LabelFrame(left, text="Edit Selected Tip Profile", padding=8)
        ed.pack(fill="x", pady=(8, 0))

        self.ed_slot_var = tk.StringVar(value="-")
        self.ed_name_var = tk.StringVar(value="Knife")
        self.ed_name_var.trace_add("write", lambda *_: self._clamp_name_var(self.ed_name_var))
        self.ed_off_var  = tk.StringVar(value="0")
        self.ed_p1_var   = tk.StringVar(value="0")
        self.ed_p2_var   = tk.StringVar(value="0")
        self.ed_p3_var   = tk.StringVar(value="0")
        self.ed_rtip_var = tk.StringVar(value="0.00")
        self.ed_boost_var = tk.BooleanVar(value=False)

        r0 = ttk.Frame(ed); r0.pack(fill="x", pady=2)
        ttk.Label(r0, text="Slot:").pack(side="left")
        ttk.Label(r0, textvariable=self.ed_slot_var, width=4, style="Hdr.TLabel").pack(side="left", padx=4)
        ttk.Label(r0, text=f"Label (≤{tcp.TIP_CUSTOM_NAME_MAX}c):").pack(side="left", padx=(8, 4))
        ttk.Combobox(r0, textvariable=self.ed_name_var, values=tcp.TIP_NAMES, width=12).pack(side="left")
        ttk.Label(r0, text="Offset (°C):").pack(side="left", padx=(10, 4))
        ttk.Entry(r0, textvariable=self.ed_off_var, width=5).pack(side="left")
        ttk.Checkbutton(r0, text="T2 Boost", variable=self.ed_boost_var).pack(side="left", padx=(10, 0))

        r1 = ttk.Frame(ed); r1.pack(fill="x", pady=4)
        ttk.Label(r1, text="Quick Presets (0=default):").pack(side="left")
        ttk.Entry(r1, textvariable=self.ed_p1_var, width=5).pack(side="left", padx=3)
        ttk.Entry(r1, textvariable=self.ed_p2_var, width=5).pack(side="left", padx=3)
        ttk.Entry(r1, textvariable=self.ed_p3_var, width=5).pack(side="left", padx=3)
        ttk.Label(r1, text="R_tip (°C/W):").pack(side="left", padx=(10, 4))
        ttk.Entry(r1, textvariable=self.ed_rtip_var, width=6).pack(side="left")

        r2 = ttk.Frame(ed); r2.pack(fill="x", pady=(4, 0))
        ttk.Button(r2, text="Save Tip Edits to Flash", command=self._save_tip_edits).pack(side="left", padx=4)

        # Right side: Docked Tip Tuning Wizard + Curves
        tbox = ttk.LabelFrame(right, text="Docked Tip Characterization & Model Tuning", padding=8)
        tbox.pack(fill="both", expand=True)

        tc = ttk.Frame(tbox); tc.pack(fill="x", pady=(0, 4))
        ttk.Label(tc, text="Target Slot:").pack(side="left")
        self.tune_slot_var = tk.StringVar(value="New")
        self.tune_slot_cb = ttk.Combobox(tc, textvariable=self.tune_slot_var, width=10, state="readonly")
        self.tune_slot_cb.pack(side="left", padx=4)
        ttk.Label(tc, text=f"Label (≤{tcp.TIP_CUSTOM_NAME_MAX}c):").pack(side="left", padx=(6, 4))
        self.tune_name_var = tk.StringVar(value="Knife")
        self.tune_name_var.trace_add("write", lambda *_: self._clamp_name_var(self.tune_name_var))
        ttk.Combobox(tc, textvariable=self.tune_name_var, values=tcp.TIP_NAMES, width=12).pack(side="left", padx=4)

        self.tune_start_btn = ttk.Button(tc, text="Start Docked Tuning (≤45°C)", command=self._start_tuning)
        self.tune_start_btn.pack(side="left", padx=6)
        self.tune_abort_btn = ttk.Button(tc, text="ABORT", command=self._abort_tuning, state="disabled")
        self.tune_abort_btn.pack(side="left", padx=2)

        self.tune_status_var = tk.StringVar(value="Dock cold tip (≤45 °C) in stand, then click Start Docked Tuning.")
        ttk.Label(tbox, textvariable=self.tune_status_var, foreground="#1565c0").pack(anchor="w", pady=(2, 4))

        self.tune_fig = Figure(figsize=(5.5, 4.2), dpi=96)
        self.tune_ax1 = self.tune_fig.add_subplot(211)
        self.tune_ax2 = self.tune_fig.add_subplot(212, sharex=self.tune_ax1)
        self.tune_ax1.set_ylabel("Temp (°C)"); self.tune_ax1.grid(True, alpha=0.3)
        self.tune_ax2.set_ylabel("Power (W)"); self.tune_ax2.set_xlabel("Time (s)"); self.tune_ax2.grid(True, alpha=0.3)
        self.tune_fig.tight_layout()
        self.tune_canvas = FigureCanvasTkAgg(self.tune_fig, master=tbox)
        self.tune_canvas.get_tk_widget().pack(fill="both", expand=True)

        tb = ttk.Frame(tbox); tb.pack(fill="x", pady=(4, 0))
        self.tune_save_btn = ttk.Button(tb, text="Save Tuned Profile to TC22 Flash", command=self._save_tuned_profile, state="disabled")
        self.tune_save_btn.pack(side="right", padx=4)

    def _build_tab_settings(self):
        tab = ttk.Frame(self.nb, padding=10)
        self.nb.add(tab, text="  Station & Tool Settings  ")

        bar = ttk.Frame(tab); bar.pack(fill="x", pady=(0, 8))
        ttk.Button(bar, text="Read All Settings from TC22", command=self._read_settings).pack(side="left", padx=4)
        ttk.Button(bar, text="Apply & Save to Flash", command=self._write_settings).pack(side="left", padx=8)

        cols = ttk.Frame(tab); cols.pack(fill="both", expand=True)
        f_sta = ttk.LabelFrame(cols, text="Station Settings (Global)", padding=10)
        f_tool = ttk.LabelFrame(cols, text="Active Tool Settings", padding=10)
        f_sta.pack(side="left", fill="both", expand=True, padx=(0, 6))
        f_tool.pack(side="left", fill="both", expand=True, padx=(6, 0))

        self.cfg_vars = {}

        def add_entry(parent, row, key, label, width=10):
            ttk.Label(parent, text=label).grid(row=row, column=0, sticky="w", pady=3, padx=(0, 8))
            v = tk.StringVar()
            ttk.Entry(parent, textvariable=v, width=width).grid(row=row, column=1, sticky="w", pady=3)
            self.cfg_vars[key] = v

        def add_combo(parent, row, key, label, values):
            ttk.Label(parent, text=label).grid(row=row, column=0, sticky="w", pady=3, padx=(0, 8))
            v = tk.StringVar()
            ttk.Combobox(parent, textvariable=v, values=values, width=14, state="readonly").grid(row=row, column=1, sticky="w", pady=3)
            self.cfg_vars[key] = v

        def add_chk(parent, row, key, label):
            v = tk.BooleanVar()
            ttk.Checkbutton(parent, text=label, variable=v).grid(row=row, column=0, columnspan=2, sticky="w", pady=3)
            self.cfg_vars[key] = v

        # Station Settings (domain 0)
        add_entry(f_sta, 0, "max_temp",   "Max Temp Limit (°C):")
        add_entry(f_sta, 1, "min_temp",   "Min Temp Limit (°C):")
        add_entry(f_sta, 2, "temp_step",  "Temp Step Size (°C):")
        add_entry(f_sta, 3, "buzzer",     "Buzzer Volume (0..10):")
        add_entry(f_sta, 4, "brightness", "LCD Brightness (1..10):")
        add_combo(f_sta, 5, "theme",      "Home Theme:", ["Classic", "Graph"])
        add_combo(f_sta, 6, "lang",       "Language:", ["Chinese", "English"])
        add_combo(f_sta, 7, "smooth",     "Temp Smoothing:", ["Raw (Off)", "Mild", "Strong"])
        add_chk(f_sta,   8, "scald",      "Scalding Protection (Lock on cold tip swap)")
        add_chk(f_sta,   9, "shut_wake",  "Shutdown Wake (Lift from stand wakes)")
        add_chk(f_sta,  10, "temp_lock",  "Temp Lock")

        # Active Tool Settings (domain 1)
        add_entry(f_tool, 0, "work_temp",   "Work Setpoint (°C):")
        add_entry(f_tool, 1, "sleep_temp",  "Sleep Temp (°C):")
        add_entry(f_tool, 2, "sleep_delay", "Sleep Delay (s):")
        add_entry(f_tool, 3, "shut_delay",  "Shutdown Delay (min):")
        add_combo(f_tool, 4, "sleep_mode",  "Sleep Mode:", ["Stand", "Power Drop"])
        add_entry(f_tool, 5, "p_min_w",     "Sleep Power Min (W):")
        add_chk(f_tool,   6, "presets_en",  "Enable Quick Presets Bar")
        add_entry(f_tool, 7, "t_p1",        "Handle Preset 1 (°C):")
        add_entry(f_tool, 8, "t_p2",        "Handle Preset 2 (°C):")
        add_entry(f_tool, 9, "t_p3",        "Handle Preset 3 (°C):")
        add_entry(f_tool, 10, "pid_kp",     "Stock PID Kp:")
        add_entry(f_tool, 11, "pid_ki",     "Stock PID Ki:")
        add_entry(f_tool, 12, "pid_kd",     "Stock PID Kd:")
        add_entry(f_tool, 13, "boost_trig", "T2 Boost Trigger (W):")
        add_entry(f_tool, 14, "boost_min",  "T2 Boost Min (°C):")
        add_entry(f_tool, 15, "boost_max",  "T2 Boost Max (°C):")
        add_entry(f_tool, 16, "boost_rat",  "T2 Boost Fallback Ratio (°C/W):")

    def _build_tab_flash(self):
        tab = ttk.Frame(self.nb, padding=10)
        self.nb.add(tab, text="  Firmware Flash  ")

        warn = ttk.Label(
            tab,
            text="WARNING: TC22 is a mains-powered 240 W soldering station. "
                 "Custom v2.00 firmware is bench-verified on C245/T245 cartridges only. "
                 "Keep a copy of stock v1.28 on hand.",
            foreground="#b71c1c",
            wraplength=980,
            font=("Sans", 9, "bold"),
        )
        warn.pack(fill="x", pady=(0, 8))

        # 1. Firmware file selection & validation
        f_bin = ttk.LabelFrame(tab, text="1. Firmware Image (.bin)", padding=10)
        f_bin.pack(fill="x", pady=(0, 8))

        row1 = ttk.Frame(f_bin); row1.pack(fill="x")
        ttk.Label(row1, text="Firmware .bin:").pack(side="left")
        repo_root = Path(__file__).resolve().parents[1]
        default_bin = repo_root / "build" / "tc22_fw.bin"
        if not default_bin.is_file():
            default_bin = repo_root / "firmware" / "stock" / "TC24_TC22_1.28_20260509.bin"
        self.flash_bin_var = tk.StringVar(value=str(default_bin) if default_bin.is_file() else "")
        ttk.Entry(row1, textvariable=self.flash_bin_var).pack(side="left", fill="x", expand=True, padx=6)
        ttk.Button(row1, text="Browse...", command=self._browse_flash_bin).pack(side="left", padx=2)
        ttk.Button(row1, text="Verify", command=self._verify_flash_bin).pack(side="left", padx=2)

        row2 = ttk.Frame(f_bin); row2.pack(fill="x", pady=(6, 0))
        ttk.Label(row2, text="8.3 Target Name:").pack(side="left")
        self.flash_name_var = tk.StringVar(value="TC22_FW.BIN")
        ttk.Entry(row2, textvariable=self.flash_name_var, width=16).pack(side="left", padx=(6, 16))
        self.flash_bin_info_var = tk.StringVar(value="Select a .bin file to inspect.")
        ttk.Label(row2, textvariable=self.flash_bin_info_var, foreground="#37474f").pack(side="left", fill="x", expand=True)

        self.flash_sha_var = tk.StringVar(value="SHA-256: ---")
        ttk.Label(f_bin, textvariable=self.flash_sha_var, font=("Monospace", 9)).pack(anchor="w", pady=(4, 0))

        # 2. Bootloader target detection
        f_dev = ttk.LabelFrame(tab, text="2. GEEBOON-MSD Bootloader Target (0484:5722)", padding=10)
        f_dev.pack(fill="x", pady=(0, 8))

        drow = ttk.Frame(f_dev); drow.pack(fill="x")
        self.flash_dev_var = tk.StringVar(value="Not detected. Connect in bootloader mode or click 'Reboot Connected TC22'.")
        ttk.Label(drow, textvariable=self.flash_dev_var, font=("Sans", 9, "bold")).pack(side="left", fill="x", expand=True)
        ttk.Button(drow, text="Scan Bootloader", command=self._scan_bootloader).pack(side="right", padx=4)
        ttk.Button(drow, text="Reboot Connected TC22 -> Bootloader", command=self._reboot_and_wait_bootloader).pack(side="right", padx=4)

        # 3. Flash action & log
        f_act = ttk.Frame(tab); f_act.pack(fill="x", pady=(0, 6))
        self.flash_btn = ttk.Button(f_act, text="Flash Firmware to TC22", command=self._start_flash)
        self.flash_btn.pack(side="left")
        self.flash_prog = ttk.Progressbar(f_act, mode="indeterminate", length=220)
        self.flash_prog.pack(side="left", padx=12)

        f_log = ttk.LabelFrame(tab, text="Flash Log", padding=6)
        f_log.pack(fill="both", expand=True)
        self.flash_log = tk.Text(f_log, height=12, state="disabled", wrap="word", font=("Monospace", 9))
        self.flash_log.pack(fill="both", expand=True)

        self._flash_target = None
        self._verify_flash_bin()
        self._scan_bootloader()

    # ------------------------------------------------------------------ #
    # Connection & Live Polling                                          #
    # ------------------------------------------------------------------ #
    def _refresh_ports(self):
        ports = list_tc22_ports()
        self.port_cb["values"] = ports
        if ports and not self.port_var.get():
            self.port_var.set(ports[0])

    def _toggle_connect(self):
        if self.connected:
            self._disconnect()
        else:
            port = self.port_var.get().strip()
            if not port:
                messagebox.showerror("Error", "Select a serial port first.")
                return
            try:
                lnk = tc22_usb.Link(port)
                lnk.hello()
                self.link = lnk
                self.connected = True
                self.conn_btn.configure(text="Disconnect")
                self.mon_t0 = time.monotonic()
                self._refresh_tips()
                self._read_settings()
                self.poll_running = True
                threading.Thread(target=self._poll_worker, daemon=True).start()
            except Exception as e:
                messagebox.showerror("Connect Failed", str(e))

    def _disconnect(self):
        self.poll_running = False
        self.connected = False
        with self.lock:
            if self.link is not None:
                try:
                    self.link.close()
                except Exception:
                    pass
                self.link = None
        self.conn_btn.configure(text="Connect")
        self.lbl_state.configure(text="DISCONNECTED")

    def _poll_worker(self):
        while self.poll_running and self.connected:
            if not self.tuning_active:
                try:
                    with self.lock:
                        if self.link is None:
                            break
                        snap = self.link.snapshot()
                        hdr = self.link.cfg_read(2, 0, 5)
                    self.ui_q.put(("snap", snap, hdr))
                except Exception:
                    time.sleep(0.3)
            time.sleep(0.2)

    def _drain_queue(self):
        try:
            while True:
                item = self.ui_q.get_nowait()
                kind = item[0]
                if kind == "snap":
                    self._handle_snap(item[1], item[2])
                elif kind == "tune_status":
                    self.tune_status_var.set(item[1])
                elif kind == "tune_plot":
                    self._draw_tune_plot(*item[1:])
                elif kind == "tune_done":
                    self._on_tune_done(item[1], item[2])
                elif kind == "tune_err":
                    self.tuning_active = False
                    self.tune_start_btn.configure(state="normal")
                    self.tune_abort_btn.configure(state="disabled")
                    self.tune_status_var.set(f"Aborted / Error: {item[1]}")
                elif kind == "flash_log":
                    self._append_flash_log(item[1])
                elif kind == "flash_boot_found":
                    self._scan_bootloader()
                elif kind == "flash_done":
                    self.flash_prog.stop()
                    self.flash_btn.configure(state="normal")
                    ok, msg = item[1], item[2]
                    if ok:
                        messagebox.showinfo("Flash Complete", msg)
                    else:
                        messagebox.showerror("Flash Failed", msg)
        except queue.Empty:
            pass
        self.after(80, self._drain_queue)

    def _handle_snap(self, s, hdr):
        t_c = s["live_c_x10"] / 10.0
        set_c = s["set_c_x10"] / 10.0
        pwr = s["power_w_x10"] / 10.0
        duty = s["duty_permille"] / 10.0
        vin = s["vin_mv"] / 1000.0
        st = STATE_NAMES.get(s["state"], str(s["state"]))
        tool = TOOL_NAMES.get(s["tool"], "NC")

        self.lbl_temp.configure(text=f"{t_c:5.1f} °C" if t_c < 450 else "---.- °C")
        self.lbl_set.configure(text=f"Set: {set_c:5.1f} °C")
        self.lbl_pwr.configure(text=f"{pwr:5.1f} W ({duty:4.1f}%)")
        self.lbl_vin.configure(text=f"{vin:4.1f} V")
        self.lbl_state.configure(text=f"{tool} | {st}")

        act = struct.unpack("<b", hdr[3:4])[0]
        if act >= 0 and act < len(self.profiles_cache):
            p = self.profiles_cache[act]
            self.lbl_tip.configure(text=f"Tip: #{act+1} {p['name']} (DOB+FF)", foreground="#00838f")
        else:
            self.lbl_tip.configure(text="Tip: Unknown (Stock PID)", foreground="#757575")

        if not self.mon_paused and t_c < 450:
            now = time.monotonic() - self.mon_t0
            self.mon_t.append(now)
            self.mon_temp.append(t_c)
            self.mon_set.append(set_c)
            self.mon_pwr.append(pwr)
            self.line_temp.set_data(self.mon_t, self.mon_temp)
            self.line_set.set_data(self.mon_t, self.mon_set)
            self.line_pwr.set_data(self.mon_t, self.mon_pwr)
            self.mon_ax1.relim(); self.mon_ax1.autoscale_view()
            self.mon_ax2.relim(); self.mon_ax2.autoscale_view()
            self.mon_canvas.draw_idle()

    def _toggle_pause(self):
        self.mon_paused = not self.mon_paused
        self.pause_btn.configure(text="Resume" if self.mon_paused else "Pause")

    def _clear_monitor(self):
        self.mon_t.clear(); self.mon_temp.clear(); self.mon_set.clear(); self.mon_pwr.clear()
        self.mon_t0 = time.monotonic()

    def _export_monitor_csv(self):
        path = filedialog.asksaveasfilename(defaultextension=".csv", filetypes=[("CSV", "*.csv")])
        if not path:
            return
        with open(path, "w", newline="") as f:
            w = csv.writer(f)
            w.writerow(["time_s", "temp_c", "set_c", "power_w"])
            for row in zip(self.mon_t, self.mon_temp, self.mon_set, self.mon_pwr):
                w.writerow([f"{row[0]:.3f}", f"{row[1]:.2f}", f"{row[2]:.1f}", f"{row[3]:.1f}"])
        messagebox.showinfo("Exported", f"Saved {len(self.mon_t)} samples to {path}")

    # ------------------------------------------------------------------ #
    # Tip Profiles Management                                            #
    # ------------------------------------------------------------------ #
    def _refresh_tips(self):
        if not self.connected:
            return
        try:
            with self.lock:
                hdr = self.link.cfg_read(2, 0, 5)
                auto_id, manual, n = hdr[0], hdr[1], hdr[2]
                profs = [tcp.read_tip_profile(self.link, i) for i in range(n)]
            self.profiles_cache = profs
            self.auto_id_var.set(bool(auto_id))
            modes = ["Auto", "Stock PID"] + [f"#{i+1} {p['name']}" for i, p in enumerate(profs)]
            self.ctrl_mode_cb["values"] = modes
            if manual == 0xFF:
                self.ctrl_mode_var.set("Auto")
            elif manual == 0xFE:
                self.ctrl_mode_var.set("Stock PID")
            elif manual < len(profs):
                self.ctrl_mode_var.set(modes[2 + manual])

            slot_choices = ["New"] + [f"#{i+1} {p['name']}" for i, p in enumerate(profs)]
            self.tune_slot_cb["values"] = slot_choices
            if self.tune_slot_var.get() not in slot_choices:
                self.tune_slot_var.set("New")

            self.tree.delete(*self.tree.get_children())
            for p in profs:
                pr = "/".join(str(x) for x in p["presets"]) if p["presets"][0] else "default"
                self.tree.insert("", "end", iid=str(p["slot"]), values=(
                    p["slot"] + 1, p["name"], f"{p['c_th']:.2f}", f"{p['r_th']:.1f}",
                    p["p_max_w"], f"{p['kp']:.1f}", f"{p['tau_cool_s']:.1f}",
                    p["tip_mohm"], f"{p['temp_offset_c']:+d}", pr, "ON" if p["boost_en"] else "OFF"
                ))
        except Exception as e:
            messagebox.showerror("Tip Refresh Error", str(e))

    def _on_tip_select(self, _ev):
        sel = self.tree.selection()
        if not sel:
            return
        slot = int(sel[0])
        if slot >= len(self.profiles_cache):
            return
        p = self.profiles_cache[slot]
        self.ed_slot_var.set(str(slot + 1))
        self.ed_name_var.set(p["name"])
        self.ed_off_var.set(str(p["temp_offset_c"]))
        self.ed_p1_var.set(str(p["presets"][0]))
        self.ed_p2_var.set(str(p["presets"][1]))
        self.ed_p3_var.set(str(p["presets"][2]))
        self.ed_rtip_var.set(f"{p['r_tip_cpw']:.2f}")
        self.ed_boost_var.set(bool(p["boost_en"]))

    def _apply_tip_global(self):
        if not self.connected:
            return
        mstr = self.ctrl_mode_var.get()
        if mstr == "Auto":
            m = 0xFF
        elif mstr == "Stock PID":
            m = 0xFE
        else:
            m = int(mstr.split()[0].lstrip("#")) - 1
        with self.lock:
            self.link.cfg_write(2, 0, bytes([1 if self.auto_id_var.get() else 0, m]), save=True)
        self._refresh_tips()

    @staticmethod
    def _clamp_name_var(var: tk.StringVar):
        val = var.get()
        clean = "".join(ch for ch in val if 32 <= ord(ch) < 127)[:tcp.TIP_CUSTOM_NAME_MAX]
        if clean != val:
            var.set(clean)

    @staticmethod
    def _encode_tip_name(text: str):
        clean = "".join(ch for ch in text.strip() if 32 <= ord(ch) < 127)[:tcp.TIP_CUSTOM_NAME_MAX]
        if not clean:
            return 10, b"\x00" * 12, "Custom 1"
        if clean in tcp.TIP_NAMES:
            return tcp.TIP_NAMES.index(clean), b"\x00" * 12, clean
        raw = clean.encode("ascii") + b"\x00" * (12 - len(clean))
        return 10, raw, clean

    def _save_tip_edits(self):
        if not self.connected or self.ed_slot_var.get() == "-":
            return
        slot = int(self.ed_slot_var.get()) - 1
        try:
            name_idx, cname_bytes, _ = self._encode_tip_name(self.ed_name_var.get())
            off = int(self.ed_off_var.get())
            rt = float(self.ed_rtip_var.get())
            prs = [int(self.ed_p1_var.get()), int(self.ed_p2_var.get()), int(self.ed_p3_var.get())]
            with self.lock:
                self.link.cfg_write(3, (slot << 8) | 1, bytes([name_idx]), save=False)
                self.link.cfg_write(3, (slot << 8) | 48, cname_bytes, save=False)
                tcp.write_tip_fields(self.link, slot, offset_c=off, r_tip_cpw=rt,
                                     boost_en=self.ed_boost_var.get(), presets=prs, save=True)
            self._refresh_tips()
            messagebox.showinfo("Saved", f"Updated Slot #{slot+1} in TC22 flash.")
        except Exception as e:
            messagebox.showerror("Save Error", str(e))

    def _backup_tips(self):
        if not self.connected:
            return
        path = filedialog.asksaveasfilename(defaultextension=".json", initialfile="user_tip_profiles.json")
        if path:
            with self.lock:
                tcp.cmd_backup(self.link, path)
            messagebox.showinfo("Backup", f"Saved tip profiles to {path}")

    def _restore_tips(self):
        if not self.connected:
            return
        path = filedialog.askopenfilename(filetypes=[("JSON", "*.json")])
        if path:
            with self.lock:
                tcp.cmd_restore(self.link, path)
            self._refresh_tips()
            messagebox.showinfo("Restore", f"Restored tip profiles from {path}")

    # ------------------------------------------------------------------ #
    # Docked Tip Tuning (PC-driven with live Temp & Power Curves)        #
    # ------------------------------------------------------------------ #
    def _start_tuning(self):
        if not self.connected or self.tuning_active:
            return
        if not messagebox.askokcancel(
            "Confirm Docked Tip Tuning",
            "Ensure the cold tip (≤ 45 °C) is safely DOCKED in the stand.\n"
            "The station will run:\n"
            "  1. Thermal Ping (100 ms @ 90%, ≤ 65 °C)\n"
            "  2. Heat-Up to 310 °C (measures C_th, P_max, Kp)\n"
            "  3. 18 s Soak at 310 °C (measures R_th)\n"
            "  4. 6 s Passive Cool (measures tau)\n\n"
            "Tip will get HOT (310 °C). Proceed?"):
            return
        self.tuning_active = True
        self.tune_abort_evt.clear()
        self.tune_start_btn.configure(state="disabled")
        self.tune_abort_btn.configure(state="normal")
        self.tune_save_btn.configure(state="disabled")
        threading.Thread(target=self._tune_worker, daemon=True).start()

    def _abort_tuning(self):
        self.tune_abort_evt.set()
        self.tune_status_var.set("Aborting...")

    def _tune_worker(self):
        ts_all, temp_all, pwr_all = [], [], []
        try:
            with self.lock:
                snap = self.link.snapshot()
            t0_c = snap["live_c_x10"] / 10.0
            amb_c = snap["ambient_c_x10"] / 10.0
            if amb_c < 5.0 or amb_c > 60.0:
                amb_c = 25.0
            if t0_c > 45.0:
                raise RuntimeError(f"Tip too hot ({t0_c:.1f} °C > 45 °C). Let it cool first.")
            if snap["error"] != 0:
                raise RuntimeError(f"Station error flags = {snap['error']}")

            # Phase 1: Cold Thermal Ping (via USB_CMD_TIP_PING)
            self.ui_q.put(("tune_status", "Step 1/4: Running Cold Thermal Ping (≤ 65 °C)..."))
            ping_csv = "/tmp/tc22_studio_ping.csv"
            with self.lock:
                self.link.run_ping(ping_csv, duty=900, pulse_ms=100, cool_ms=1700,
                                   max_c=65.0, pre_ms=200, loop_hz=0, rate=50)
            if self.tune_abort_evt.is_set():
                raise RuntimeError("Cancelled by user")

            # Parse ping ratios
            with open(ping_csv) as f:
                prows = list(csv.DictReader(f))
            i_heat = next(i for i, r in enumerate(prows) if float(r["duty_permille"]) > 500)
            t_heat = float(prows[i_heat]["ms"])
            i_cool = next(i for i in range(i_heat + 1, len(prows)) if float(prows[i]["duty_permille"]) == 0)
            t_cool = float(prows[i_cool]["ms"])
            t_pre = statistics.mean(float(r["raw_c_x10"]) / 10.0 for r in prows[:i_heat] if float(r["raw_c_x10"]) < 4500)
            def win(a, b):
                v = [float(r["raw_c_x10"]) / 10.0 - t_pre for r in prows
                     if t_cool + a <= float(r["ms"]) <= t_cool + b and float(r["raw_c_x10"]) < 4500]
                return statistics.mean(v) if v else 0.0
            ma, mb, mc = win(100, 250), win(600, 900), win(1200, 1600)
            r_ba = mb / ma if ma > 0.3 else 1.0
            r_ca = mc / ma if ma > 0.3 else 1.0
            mohms = [int(r["tip_mohm"]) for r in prows if 500 < int(r["tip_mohm"]) < 10000]
            tip_mohm = int(statistics.median(mohms)) if mohms else 2500

            # Phase 2 & 3: Cold Heat-Up to 310 C + 18 s Soak (via USB_CMD_PID_DOB)
            self.ui_q.put(("tune_status", "Step 2-3/4: Heating to 310 °C & 18 s Soak (measuring C_th, P_max, R_th)..."))
            dob_csv = "/tmp/tc22_studio_dob.csv"
            with self.lock:
                self.link.run_dob_ff(dob_csv, [310], hold_s=22, c_th=2.3, r_th=38.0,
                                     p_max=165, wn=8.0, kp=36.0, rate=50, dock=True)
            if self.tune_abort_evt.is_set():
                raise RuntimeError("Cancelled by user")

            with open(dob_csv) as f:
                drows = [{
                    "ms": float(r["ms"]),
                    "raw": float(r["raw_c_x10"]) / 10.0,
                    "pwr": float(r["power_w_x10"]) / 10.0,
                } for r in csv.DictReader(f) if float(r["raw_c_x10"]) < 4500]
            t_base = drows[0]["ms"]
            for r in drows:
                ts_all.append((r["ms"] - t_base) / 1000.0)
                temp_all.append(r["raw"])
                pwr_all.append(r["pwr"])
            self.ui_q.put(("tune_plot", list(ts_all), list(temp_all), list(pwr_all)))

            # Compute C_th, P_max, Kp over 80..220 C
            r_lo = next(r for r in drows if r["raw"] >= 80.0)
            r_hi = next(r for r in drows if r["raw"] >= 220.0)
            dt_s = max(0.2, (r_hi["ms"] - r_lo["ms"]) / 1000.0)
            slope = (r_hi["raw"] - r_lo["raw"]) / dt_s
            pmax_vals = [r["pwr"] for r in drows if r_lo["ms"] <= r["ms"] <= r_hi["ms"] and r["pwr"] > 40.0]
            p_max = statistics.mean(pmax_vals) if pmax_vals else 165.0
            c_th = max(0.8, min(8.0, p_max / max(10.0, slope)))
            kp = max(15.0, min(90.0, (2.6 * c_th / p_max) * 1000.0))

            # Idle power over last 5 s of soak
            t_end = drows[-1]["ms"]
            tail = [r["pwr"] for r in drows if r["ms"] >= t_end - 5000.0]
            p_idle = max(2.0, min(40.0, statistics.mean(tail) if tail else 7.5))
            r_th = max(12.0, min(120.0, (310.0 - amb_c) / p_idle))

            # Phase 4: 6 s Passive Cool (heater OFF) -> tau_cool_s
            self.ui_q.put(("tune_status", "Step 4/4: 6 s Passive Cool (measuring tau)..."))
            cool_csv = "/tmp/tc22_studio_cool.csv"
            with self.lock:
                self.link.run_cooldown(cool_csv, stop_c=50.0, rate=20, max_s=6)
            with open(cool_csv) as f:
                crows = [{
                    "ms": float(r["ms"]),
                    "raw": float(r["raw_c_x10"]) / 10.0,
                } for r in csv.DictReader(f) if float(r["raw_c_x10"]) < 4500]
            for r in crows:
                ts_all.append((r["ms"] - t_base) / 1000.0)
                temp_all.append(r["raw"])
                pwr_all.append(0.0)
            self.ui_q.put(("tune_plot", list(ts_all), list(temp_all), list(pwr_all)))

            tau_s = r_th * c_th
            if len(crows) >= 20:
                t_c0 = statistics.mean(r["raw"] for r in crows[5:15])
                t_c1 = statistics.mean(r["raw"] for r in crows[-10:])
                dt_c = (crows[-5]["ms"] - crows[10]["ms"]) / 1000.0
                if dt_c > 1.0 and (t_c0 - t_c1) >= 1.5 and t_c1 > amb_c + 10.0:
                    tau_s = max(20.0, min(300.0, dt_c / math.log((t_c0 - amb_c) / (t_c1 - amb_c))))

            name_idx, cname_bytes, disp_name = self._encode_tip_name(self.tune_name_var.get())
            prof = {
                "valid": 1,
                "name_idx": name_idx,
                "custom_name_bytes": cname_bytes,
                "display_name": disp_name,
                "boost_en": 0,
                "temp_offset_c": 0,
                "r_ba": r_ba,
                "r_ca": r_ca,
                "tip_mohm": tip_mohm,
                "p_max_w": int(round(p_max)),
                "c_th": c_th,
                "r_th": r_th,
                "kp": kp,
                "tau_cool_s": tau_s,
                "r_tip_cpw": 0.0,
                "presets": [0, 0, 0],
            }
            self.ui_q.put(("tune_done", prof, (ts_all, temp_all, pwr_all)))
        except Exception as e:
            try:
                with self.lock:
                    if self.link is not None:
                        self.link.bench_abort()
            except Exception:
                pass
            self.ui_q.put(("tune_err", str(e)))

    def _draw_tune_plot(self, ts, temps, pwrs):
        self.tune_ax1.clear(); self.tune_ax2.clear()
        self.tune_ax1.plot(ts, temps, color="#1976d2", lw=1.8, label="Tip Temp (°C)")
        self.tune_ax1.axhline(310, color="gray", ls="--", lw=0.8)
        self.tune_ax1.set_ylabel("Temp (°C)"); self.tune_ax1.grid(True, alpha=0.3); self.tune_ax1.legend(fontsize=8)
        self.tune_ax2.plot(ts, pwrs, color="#d32f2f", lw=1.4, label="Power (W)")
        self.tune_ax2.set_ylabel("Power (W)"); self.tune_ax2.set_xlabel("Time (s)")
        self.tune_ax2.grid(True, alpha=0.3); self.tune_ax2.legend(fontsize=8)
        self.tune_fig.tight_layout()
        self.tune_canvas.draw_idle()

    def _on_tune_done(self, prof, trace):
        self.tuning_active = False
        self.last_tune_profile = prof
        self.last_tune_trace = trace
        self.tune_start_btn.configure(state="normal")
        self.tune_abort_btn.configure(state="disabled")
        self.tune_save_btn.configure(state="normal")
        self.tune_status_var.set(
            f"DONE! C={prof['c_th']:.2f} J/K  R={prof['r_th']:.1f} K/W  P={prof['p_max_w']}W  "
            f"Kp={prof['kp']:.1f}  tau={prof['tau_cool_s']:.1f}s  mOhm={prof['tip_mohm']}  "
            f"Ba={prof['r_ba']:.2f} Ca={prof['r_ca']:.2f}"
        )

    def _save_tuned_profile(self):
        if not self.connected or self.last_tune_profile is None:
            return
        p = self.last_tune_profile
        s_str = self.tune_slot_var.get()
        if s_str == "New":
            slot = len(self.profiles_cache)
        else:
            slot = int(s_str.split()[0].lstrip("#")) - 1
        raw = struct.pack(
            tcp.TIP_PROFILE_FMT,
            1, p["name_idx"], p["boost_en"], p["temp_offset_c"],
            p["r_ba"], p["r_ca"], p["tip_mohm"], p["p_max_w"],
            p["c_th"], p["r_th"], p["kp"], p["tau_cool_s"], p["r_tip_cpw"],
            p["presets"][0], p["presets"][1], p["presets"][2], 0,
            p.get("custom_name_bytes", b"\x00" * 12),
        )
        with self.lock:
            self.link.cfg_write(3, slot << 8, raw, save=False)
            self.link.cfg_write(2, 0, self.link.cfg_read(2, 0, 1), save=True)
        self._refresh_tips()
        messagebox.showinfo("Saved", f"Saved tuned {p.get('display_name', tcp.TIP_NAMES[p['name_idx']])} profile to Slot #{slot+1} in TC22 flash!")

    # ------------------------------------------------------------------ #
    # Station & Tool Settings Read / Write                               #
    # ------------------------------------------------------------------ #
    def _read_settings(self):
        if not self.connected:
            return
        try:
            with self.lock:
                s0 = self.link.cfg_read(0, 0, 20)
                t1 = self.link.cfg_read(1, 0, 52)

            max_t, min_t, step_t = struct.unpack_from("<HHH", s0, 4)
            self.cfg_vars["max_temp"].set(str(max_t))
            self.cfg_vars["min_temp"].set(str(min_t))
            self.cfg_vars["temp_step"].set(str(step_t))
            self.cfg_vars["smooth"].set(["Raw (Off)", "Mild", "Strong"][min(2, s0[0x0E])])
            self.cfg_vars["buzzer"].set(str(s0[0x0F] & 0x0F))
            self.cfg_vars["brightness"].set(str(s0[0x0F] >> 4))
            self.cfg_vars["theme"].set("Graph" if (s0[0x10] & 0x0F) == 1 else "Classic")
            self.cfg_vars["shut_wake"].set(bool((s0[0x10] >> 5) & 1))
            self.cfg_vars["scald"].set(bool((s0[0x10] >> 7) & 1))
            self.cfg_vars["temp_lock"].set(bool(s0[0x11]))
            self.cfg_vars["lang"].set("English" if s0[0x12] else "Chinese")

            wt, st, sd = struct.unpack_from("<HHH", t1, 0)
            kp, ki, kd = struct.unpack_from("<fff", t1, 0x0C)
            p1, p2, p3 = struct.unpack_from("<HHH", t1, 0x28)
            self.cfg_vars["work_temp"].set(str(wt))
            self.cfg_vars["sleep_temp"].set(str(st))
            self.cfg_vars["sleep_delay"].set(str(sd))
            self.cfg_vars["shut_delay"].set(str(t1[0x06]))
            self.cfg_vars["pid_kp"].set(f"{kp:.1f}")
            self.cfg_vars["pid_ki"].set(f"{ki:.1f}")
            self.cfg_vars["pid_kd"].set(f"{kd:.1f}")
            self.cfg_vars["t_p1"].set(str(p1))
            self.cfg_vars["t_p2"].set(str(p2))
            self.cfg_vars["t_p3"].set(str(p3))
            self.cfg_vars["boost_rat"].set(f"{(t1[0x2E] >> 1) * 0.1:.1f}")
            self.cfg_vars["boost_trig"].set(str(t1[0x2F]))
            self.cfg_vars["boost_min"].set(str(t1[0x30]))
            self.cfg_vars["boost_max"].set(str(t1[0x31]))
            self.cfg_vars["presets_en"].set(bool(t1[0x32] & 0x08))
            sm = t1[0x32] >> 4
            self.cfg_vars["sleep_mode"].set("Power Drop" if sm == 2 else "Stand")
            self.cfg_vars["p_min_w"].set(str(t1[0x33]))
        except Exception as e:
            messagebox.showerror("Read Settings Error", str(e))

    def _write_settings(self):
        if not self.connected:
            return
        try:
            with self.lock:
                s0 = bytearray(self.link.cfg_read(0, 0, 20))
                t1 = bytearray(self.link.cfg_read(1, 0, 52))

            struct.pack_into("<HHH", s0, 4,
                             int(self.cfg_vars["max_temp"].get()),
                             int(self.cfg_vars["min_temp"].get()),
                             int(self.cfg_vars["temp_step"].get()))
            s0[0x0E] = ["Raw (Off)", "Mild", "Strong"].index(self.cfg_vars["smooth"].get())
            buz = max(0, min(10, int(self.cfg_vars["buzzer"].get())))
            bri = max(1, min(10, int(self.cfg_vars["brightness"].get())))
            s0[0x0F] = (bri << 4) | buz
            thm = 1 if self.cfg_vars["theme"].get() == "Graph" else 0
            s0[0x10] = (s0[0x10] & 0x50) | thm | (0x20 if self.cfg_vars["shut_wake"].get() else 0) | (0x80 if self.cfg_vars["scald"].get() else 0)
            s0[0x11] = 1 if self.cfg_vars["temp_lock"].get() else 0
            s0[0x12] = 1 if self.cfg_vars["lang"].get() == "English" else 0

            struct.pack_into("<HHH", t1, 0,
                             int(self.cfg_vars["work_temp"].get()),
                             int(self.cfg_vars["sleep_temp"].get()),
                             int(self.cfg_vars["sleep_delay"].get()))
            t1[0x06] = max(0, min(255, int(self.cfg_vars["shut_delay"].get())))
            struct.pack_into("<fff", t1, 0x0C,
                             float(self.cfg_vars["pid_kp"].get()),
                             float(self.cfg_vars["pid_ki"].get()),
                             float(self.cfg_vars["pid_kd"].get()))
            struct.pack_into("<HHH", t1, 0x28,
                             int(self.cfg_vars["t_p1"].get()),
                             int(self.cfg_vars["t_p2"].get()),
                             int(self.cfg_vars["t_p3"].get()))
            rat_x10 = max(1, min(50, int(round(float(self.cfg_vars["boost_rat"].get()) * 10.0))))
            t1[0x2E] = (t1[0x2E] & 1) | ((rat_x10 & 0x7F) << 1)
            t1[0x2F] = max(1, min(100, int(self.cfg_vars["boost_trig"].get())))
            t1[0x30] = max(1, min(50, int(self.cfg_vars["boost_min"].get())))
            t1[0x31] = max(1, min(50, int(self.cfg_vars["boost_max"].get())))
            smode = 2 if self.cfg_vars["sleep_mode"].get() == "Power Drop" else 1
            t1[0x32] = (t1[0x32] & 0x07) | (0x08 if self.cfg_vars["presets_en"].get() else 0) | (smode << 4)
            t1[0x33] = max(0, min(255, int(self.cfg_vars["p_min_w"].get())))

            with self.lock:
                self.link.cfg_write(0, 4, bytes(s0[4:20]), save=False)
                self.link.cfg_write(1, 0, bytes(t1[0:52]), save=True)
            messagebox.showinfo("Saved", "Station & Tool settings applied and saved to TC22 flash!")
        except Exception as e:
            messagebox.showerror("Write Settings Error", str(e))

    # ------------------------------------------------------------------ #
    # Firmware Flashing (Linux mtools / Windows removable drive)         #
    # ------------------------------------------------------------------ #
    def _append_flash_log(self, msg):
        self.flash_log.configure(state="normal")
        self.flash_log.insert("end", f"[{time.strftime('%H:%M:%S')}] {msg}\n")
        self.flash_log.see("end")
        self.flash_log.configure(state="disabled")

    def _browse_flash_bin(self):
        repo_root = Path(__file__).resolve().parents[1]
        p = filedialog.askopenfilename(
            initialdir=str(repo_root),
            filetypes=[("Firmware binary", "*.bin"), ("All files", "*.*")],
        )
        if p:
            self.flash_bin_var.set(p)
            self._verify_flash_bin()

    def _verify_flash_bin(self):
        p = self.flash_bin_var.get().strip()
        if not p:
            self.flash_bin_info_var.set("No firmware .bin selected.")
            self.flash_sha_var.set("SHA-256: ---")
            return False
        ok, info, sha = validate_firmware_bin(p)
        self.flash_bin_info_var.set(info)
        self.flash_sha_var.set(f"SHA-256: {sha}" if sha else "SHA-256: ---")
        return ok

    def _scan_bootloader(self):
        tgt = detect_bootloader_target()
        self._flash_target = tgt
        if tgt:
            mp = f" (mounted at {tgt['mountpoint']})" if tgt.get("mountpoint") and tgt["os"] == "linux" else ""
            self.flash_dev_var.set(f"Ready: {tgt['label']} at {tgt['target']}{mp}")
        else:
            self.flash_dev_var.set("Not detected. Hold encoder while plugging USB-C or click 'Reboot Connected TC22'.")
        return tgt

    def _reboot_and_wait_bootloader(self):
        if not self.connected:
            messagebox.showinfo("Not Connected", "Connect to a running TC22 first, or hold the encoder button while plugging USB-C.")
            return
        if not messagebox.askyesno("Bootloader", "Reboot TC22 into GEEBOON-MSD bootloader mode?"):
            return
        with self.lock:
            self.link.send(tc22_usb.MSG_BOOT)
        self._disconnect()
        self._append_flash_log("Sent BOOT command; waiting for GEEBOON-MSD to enumerate...")

        def wait_worker():
            for _ in range(20):
                time.sleep(0.5)
                if detect_bootloader_target() is not None:
                    self.ui_q.put(("flash_log", "GEEBOON-MSD bootloader detected."))
                    self.ui_q.put(("flash_boot_found",))
                    return
            self.ui_q.put(("flash_log", "Timed out waiting for GEEBOON-MSD. Try scanning again."))
            self.ui_q.put(("flash_boot_found",))

        threading.Thread(target=wait_worker, daemon=True).start()

    def _start_flash(self):
        bin_path = self.flash_bin_var.get().strip()
        ok, info, sha = validate_firmware_bin(bin_path)
        self.flash_bin_info_var.set(info)
        self.flash_sha_var.set(f"SHA-256: {sha}" if sha else "SHA-256: ---")
        if not ok:
            messagebox.showerror("Invalid Firmware", info)
            return

        tgt = self._scan_bootloader()
        if not tgt:
            messagebox.showerror("Bootloader Not Found", "GEEBOON-MSD (0484:5722) was not detected.")
            return

        target_name = sanitize_83_name(self.flash_name_var.get())
        self.flash_name_var.set(target_name)
        size = Path(bin_path).stat().st_size

        confirm = (
            f"Flash firmware to {tgt['target']} ({tgt['label']})?\n\n"
            f"File: {Path(bin_path).name} ({size:,} B)\n"
            f"Target 8.3 Name: {target_name}\n"
            f"SHA-256: {sha}\n\n"
            "Do NOT unplug USB until 'UPDATA SUCCESS! PLEASE UNPLUG USB.' appears on the TC22 screen."
        )
        if not messagebox.askyesno("Confirm Firmware Flash", confirm):
            return

        self.flash_btn.configure(state="disabled")
        self.flash_prog.start(12)
        threading.Thread(target=self._flash_worker, args=(bin_path, target_name, tgt, sha), daemon=True).start()

    def _flash_worker(self, bin_path, target_name, tgt, sha):
        try:
            if tgt["os"] == "windows":
                dst = Path(tgt["target"]) / target_name
                self.ui_q.put(("flash_log", f"Writing {bin_path} -> {dst} ..."))
                data = Path(bin_path).read_bytes()
                with open(dst, "wb") as f:
                    f.write(data)
                    f.flush()
                    os.fsync(f.fileno())
                self.ui_q.put(("flash_log", "Write complete. Wait for 'UPDATA SUCCESS! PLEASE UNPLUG USB.' on TC22 display."))
                self.ui_q.put(("flash_done", True, "Firmware written.\nWait for 'UPDATA SUCCESS! PLEASE UNPLUG USB.' on the TC22 display before unplugging."))
                return

            if tgt["os"] == "linux":
                if not shutil.which("mcopy"):
                    raise RuntimeError("mtools ('mcopy') is required on Linux. Install it with: sudo apt install mtools")
                dev = tgt["target"]
                mp = tgt.get("mountpoint")
                if mp:
                    self.ui_q.put(("flash_log", f"Unmounting {dev} from {mp}..."))
                    subprocess.run(["udisksctl", "unmount", "-b", dev], check=True, capture_output=True, text=True)

                mcopy_cmd = ["mcopy", "-o", "-i", dev, bin_path, f"::/{target_name}"]
                env = os.environ.copy()
                env["MTOOLS_SKIP_CHECK"] = "1"

                if os.access(dev, os.W_OK):
                    self.ui_q.put(("flash_log", f"Running: MTOOLS_SKIP_CHECK=1 {' '.join(mcopy_cmd)}"))
                    res = subprocess.run(mcopy_cmd, env=env, capture_output=True, text=True)
                elif shutil.which("pkexec"):
                    cmd = ["pkexec", "env", "MTOOLS_SKIP_CHECK=1"] + mcopy_cmd
                    self.ui_q.put(("flash_log", f"Requesting authorization via pkexec for {dev}..."))
                    res = subprocess.run(cmd, capture_output=True, text=True)
                elif (os.environ.get("DISPLAY") or os.environ.get("WAYLAND_DISPLAY")) and (
                    shutil.which("zenity") or shutil.which("kdialog")
                ):
                    cmd_str = f"MTOOLS_SKIP_CHECK=1 {' '.join(mcopy_cmd)}"
                    prompt_txt = (
                        "Action:\n  Flash TC22 firmware via mtools\n\n"
                        f"Details:\n  Target: {dev} (GEEBOON-MSD)\n  Image: {Path(bin_path).name}\n  SHA-256: {sha}\n\n"
                        f"Command:\n  {cmd_str}\n\n"
                        "Enter sudo password:"
                    )
                    fd, askpass_path = tempfile.mkstemp(prefix="tc22_askpass_")
                    try:
                        with os.fdopen(fd, "w") as af:
                            if shutil.which("zenity"):
                                af.write(f"#!/bin/bash\nzenity --entry --title='Authentication Required - TC22 Studio' --width=550 --hide-text --text={prompt_txt!r} 2>/dev/null\n")
                            else:
                                af.write(f"#!/bin/bash\nkdialog --title 'Authentication Required - TC22 Studio' --password {prompt_txt!r} 2>/dev/null\n")
                        os.chmod(askpass_path, 0o700)
                        senv = env.copy()
                        senv["SUDO_ASKPASS"] = askpass_path
                        res = subprocess.run(["sudo", "-A", "env", "MTOOLS_SKIP_CHECK=1"] + mcopy_cmd, env=senv, capture_output=True, text=True)
                    finally:
                        try:
                            os.unlink(askpass_path)
                        except OSError:
                            pass
                else:
                    raise RuntimeError(
                        f"No write permission on {dev} and no graphical auth helper (pkexec/zenity/kdialog). "
                        f"Run in terminal:\n  sudo MTOOLS_SKIP_CHECK=1 {' '.join(mcopy_cmd)}"
                    )

                if res.returncode != 0:
                    err = (res.stderr or res.stdout or f"exit {res.returncode}").strip()
                    raise RuntimeError(err)

                subprocess.run(["sync"], check=False)
                self.ui_q.put(("flash_log", "mcopy finished. Wait for 'UPDATA SUCCESS! PLEASE UNPLUG USB.' on TC22 display."))
                self.ui_q.put(("flash_done", True, "Firmware written via mcopy.\nWait for 'UPDATA SUCCESS! PLEASE UNPLUG USB.' on the TC22 display before unplugging."))
                return

            raise RuntimeError(f"Unsupported OS for built-in flashing: {sys.platform}")
        except Exception as e:
            self.ui_q.put(("flash_log", f"ERROR: {e}"))
            self.ui_q.put(("flash_done", False, str(e)))

    def _reboot_boot(self):
        if not self.connected:
            return
        if messagebox.askyesno("Bootloader", "Reboot TC22 into GEEBOON-MSD bootloader mode?"):
            with self.lock:
                self.link.send(tc22_usb.MSG_BOOT)
            self._disconnect()

    def _on_close(self):
        self.tune_abort_evt.set()
        self._disconnect()
        self.destroy()


if __name__ == "__main__":
    app = TC22Studio()
    app.mainloop()
