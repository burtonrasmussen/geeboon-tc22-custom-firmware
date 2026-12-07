#!/usr/bin/env python3
"""Analysis helpers for TC22 v1.33 docked bench captures (thermal pings, PID steps, relay)."""

import argparse
import csv
import math
import statistics
from pathlib import Path


def load_capture(csv_path: str):
    rows = []
    with open(csv_path, newline="") as f:
        for r in csv.DictReader(f):
            rows.append({
                "ms": int(r["ms"]),
                "set_c": float(r["set_c_x10"]) / 10.0,
                "raw_c": float(r["raw_c_x10"]) / 10.0,
                "disp_c": float(r["display_c_x10"]) / 10.0,
                "amb_c": float(r["ambient_c_x10"]) / 10.0,
                "power_w": float(r["power_w_x10"]) / 10.0,
                "duty": int(r["duty_permille"]) / 10.0,
                "curr_ma": int(r["current_ma"]),
                "vin_mv": int(r["vin_mv"]),
                "tip_mohm": int(r["tip_mohm"]),
                "freq": int(r["pid_freq_hz"]),
                "state": int(r["state"]),
                "error": int(r["error"]),
                "flags": int(r["flags"]),
            })
    events = []
    ev_path = Path(csv_path + ".events.csv")
    if ev_path.exists():
        with open(ev_path, newline="") as f:
            for r in csv.DictReader(f):
                events.append((int(r["device_ms"]), r["event"]))
    return rows, events


def _linreg_slope(ts, ys):
    n = len(ts)
    if n < 2:
        return 0.0
    mx = sum(ts) / n
    my = sum(ys) / n
    num = sum((x - mx) * (y - my) for x, y in zip(ts, ys))
    den = sum((x - mx) ** 2 for x in ts)
    return num / den if den > 1e-12 else 0.0


def analyze_ping(csv_path: str, label: str = None):
    rows, events = load_capture(csv_path)
    label = label or Path(csv_path).stem
    ev_map = {}
    for ms, ev in events:
        ev_map.setdefault(ev, ms)

    # Locate phase boundaries from events or flags byte (2=pre, 3=heat, 4=cool)
    t_heat = ev_map.get("ping_heat")
    t_cool = ev_map.get("ping_cool") or ev_map.get("ping_cap")
    if t_heat is None:
        heat_rows = [r for r in rows if (r["flags"] & 0x0F) == 3]
        t_heat = heat_rows[0]["ms"] if heat_rows else rows[0]["ms"]
    if t_cool is None:
        cool_rows = [r for r in rows if (r["flags"] & 0x0F) == 4]
        t_cool = cool_rows[0]["ms"] if cool_rows else rows[-1]["ms"]

    pre = [r for r in rows if r["ms"] < t_heat]
    heat = [r for r in rows if t_heat <= r["ms"] <= t_cool]
    cool = [r for r in rows if r["ms"] > t_cool]

    t0_c = statistics.mean(r["raw_c"] for r in pre) if pre else rows[0]["raw_c"]
    pre_std = statistics.stdev(r["raw_c"] for r in pre) if len(pre) > 2 else 0.0
    peak_row = max(rows, key=lambda r: r["raw_c"])
    peak_dt = peak_row["raw_c"] - t0_c
    t_peak_ms = peak_row["ms"] - t_heat
    tip_mohm = statistics.median(r["tip_mohm"] for r in rows if r["tip_mohm"] > 0) if any(r["tip_mohm"] > 0 for r in rows) else 0

    # Heating slope (C/s)
    heat_slope = _linreg_slope([(r["ms"] - t_heat) / 1000.0 for r in heat],
                               [r["raw_c"] - t0_c for r in heat])

    # Cooling metrics: early slope (0..300ms after peak) and late ratio (mean 500..800ms / mean 100..250ms)
    t_pk = peak_row["ms"]
    cool_early = [r for r in rows if t_pk <= r["ms"] <= t_pk + 300]
    cool_slope_300 = _linreg_slope([(r["ms"] - t_pk) / 1000.0 for r in cool_early],
                                   [r["raw_c"] - t0_c for r in cool_early])

    win_a = [r["raw_c"] - t0_c for r in rows if t_cool + 100 <= r["ms"] <= t_cool + 250]
    win_b = [r["raw_c"] - t0_c for r in rows if t_cool + 600 <= r["ms"] <= t_cool + 900]
    win_c = [r["raw_c"] - t0_c for r in rows if t_cool + 1200 <= r["ms"] <= t_cool + 1600]
    ma = statistics.mean(win_a) if win_a else 0.0
    mb = statistics.mean(win_b) if win_b else 0.0
    mc = statistics.mean(win_c) if win_c else 0.0
    ratio_ba = (mb / ma) if abs(ma) > 0.2 else 0.0
    ratio_ca = (mc / ma) if abs(ma) > 0.2 else 0.0

    # Exponential decay fit ln(dT) vs t over 100..1000ms post-peak where dT > 1.0C
    exp_pts = [((r["ms"] - t_pk) / 1000.0, math.log(r["raw_c"] - t0_c))
               for r in rows if t_pk + 80 <= r["ms"] <= t_pk + 1200 and (r["raw_c"] - t0_c) > 1.0]
    k_decay = -_linreg_slope([p[0] for p in exp_pts], [p[1] for p in exp_pts]) if len(exp_pts) >= 5 else 0.0
    tau_s = (1.0 / k_decay) if k_decay > 1e-4 else 0.0

    return {
        "label": label,
        "samples": len(rows),
        "t0_c": t0_c,
        "pre_std": pre_std,
        "peak_dt": peak_dt,
        "t_peak_ms": t_peak_ms,
        "pulse_ms": t_cool - t_heat,
        "heat_slope": heat_slope,
        "cool_slope_300": cool_slope_300,
        "dt_100_250": ma,
        "dt_600_900": mb,
        "dt_1200_1600": mc,
        "ratio_ba": ratio_ba,
        "ratio_ca": ratio_ca,
        "tau_s": tau_s,
        "tip_mohm": tip_mohm,
        "capped": "ping_cap" in ev_map,
    }


def analyze_relay(csv_path: str):
    rows, events = load_capture(csv_path)
    hi_ms = [ms for ms, ev in events if ev == "relay_hi"]
    lo_ms = [ms for ms, ev in events if ev == "relay_lo"]
    periods_s = [(hi_ms[i + 1] - hi_ms[i]) / 1000.0 for i in range(len(hi_ms) - 1)]
    if len(periods_s) < 2:
        periods_s = [(lo_ms[i + 1] - lo_ms[i]) / 1000.0 for i in range(len(lo_ms) - 1)]

    # Use last half of relay run for steady limit-cycle amplitude
    t_start = hi_ms[1] if len(hi_ms) >= 2 else (rows[0]["ms"] if rows else 0)
    t_end = lo_ms[-1] if lo_ms else (rows[-1]["ms"] if rows else 0)
    seg = [r for r in rows if t_start <= r["ms"] <= t_end]
    temps = [r["raw_c"] for r in seg]
    duties = [r["duty"] for r in seg if r["duty"] > 0]
    d_amp = (statistics.median(duties) / 2.0) if duties else 0.0  # duty % half-amplitude
    a_amp = ((max(temps) - min(temps)) / 2.0) if temps else 0.0
    pu = statistics.mean(periods_s[1:] if len(periods_s) > 2 else periods_s) if periods_s else 0.0
    ku_pct = (4.0 * d_amp / (math.pi * a_amp)) if a_amp > 0.05 else 0.0

    print(f"=== Relay Analysis: {csv_path} ===")
    print(f"  Samples: {len(rows)}, relay_hi edges: {len(hi_ms)}, relay_lo edges: {len(lo_ms)}")
    print(f"  Periods (s): {[round(p, 3) for p in periods_s]}")
    print(f"  Mean Pu = {pu:.3f} s")
    print(f"  Limit cycle: min={min(temps):.1f}C, max={max(temps):.1f}C, amplitude a={a_amp:.2f}C")
    print(f"  Duty high median={d_amp*2:.1f}% (d={d_amp:.1f}%), Ku={ku_pct:.2f} %/C (or {ku_pct*10:.1f} permille/C)")


def main():
    ap = argparse.ArgumentParser(description="Analyze TC22 bench captures")
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("ping", help="Compare one or more thermal ping CSVs")
    p.add_argument("csvs", nargs="+")
    r = sub.add_parser("relay", help="Analyze a PID relay CSV")
    r.add_argument("csv")
    args = ap.parse_args()

    if args.cmd == "ping":
        print(f"{'Tip':<22} {'T0':>5} {'dT_pk':>6} {'t_pk':>6} {'dT/dt+':>8} {'dT/dt-':>8} {'R_ba':>6} {'R_ca':>6} {'tau_s':>6} {'mOhm':>6}")
        print("-" * 92)
        for path in args.csvs:
            m = analyze_ping(path)
            cap = "*" if m["capped"] else ""
            print(f"{m['label']:<22} {m['t0_c']:5.1f} {m['peak_dt']:5.1f}{cap:<1} "
                  f"{m['t_peak_ms']:4d}ms {m['heat_slope']:7.1f}  {m['cool_slope_300']:7.1f}  "
                  f"{m['ratio_ba']:6.3f} {m['ratio_ca']:6.3f} {m['tau_s']:6.2f} {m['tip_mohm']:6.0f}")
    elif args.cmd == "relay":
        analyze_relay(args.csv)


if __name__ == "__main__":
    main()
