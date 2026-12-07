#!/usr/bin/env python3
"""Offline validation & closed-loop simulation of 1-node DOB + Feedforward on TC22 data."""

import csv
import math
import random
import statistics
from pathlib import Path
import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt

CAP = Path(__file__).resolve().parents[2] / "captures"
ART = Path("/home/burton/.gemini/antigravity/brain/32d104a0-0872-4efa-bfd1-4e5ad4dce5df")
ANA = Path("/home/burton/Documents/1 - Project Stuff/TC22 Soldering Station/analysis")


def load_csv(path):
    rows = []
    with open(path) as f:
        for r in csv.DictReader(f):
            rows.append({
                "ms": int(r["ms"]),
                "raw_c": int(r["raw_c_x10"]) / 10.0,
                "amb_c": int(r["ambient_c_x10"]) / 10.0,
                "power_w": int(r["power_w_x10"]) / 10.0,
                "duty": int(r["duty_permille"]) / 10.0,
            })
    return rows


def replay_dob_on_joint50():
    rows = load_csv(CAP / "tc22_joint50.csv")
    dt = 0.02
    c_th = 2.50
    r_th = 40.0  # Note: joint50 idled at 6.0W for (250-33)=217K -> R_th ~ 36-40 K/W in air
    # Estimate actual R_th from first 20s steady air baseline
    ss = rows[100:1000]
    p_idle = statistics.mean(r["power_w"] for r in ss)
    dT_idle = statistics.mean(r["raw_c"] - r["amb_c"] for r in ss)
    r_th = dT_idle / max(p_idle, 0.5)
    print(f"joint50 baseline: P_idle={p_idle:.2f}W, dT={dT_idle:.1f}K => R_th={r_th:.1f} K/W")

    lag = 3  # 60 ms
    results = {}
    for wn in (6.0, 8.0, 10.0):
        zeta = 0.85
        g1 = 2.0 * zeta * wn
        g2 = c_th * wn * wn
        t_hat = rows[0]["raw_c"]
        q_hat = 0.0
        q_series = []
        p_hist = [rows[0]["power_w"]] * (lag + 1)
        for r in rows:
            p_del = p_hist[0]
            p_hist = p_hist[1:] + [r["power_w"]]
            p_loss = (t_hat - r["amb_c"]) / r_th
            e_obs = r["raw_c"] - t_hat
            t_hat += (((p_del - p_loss - q_hat) / c_th) + g1 * e_obs) * dt
            q_hat += (-g2 * e_obs) * dt
            q_series.append(q_hat)
        ss_q = q_series[200:1000]
        gp_q = q_series[5600:5900]
        print(f"  Luenberger wn={wn:4.1f} rad/s: air noise std={statistics.stdev(ss_q):4.2f}W, "
              f"ground-plane peak q_hat={max(gp_q):5.1f}W")
        results[wn] = q_series
    return rows, results


def simulate_closed_loop(mode, scenario, seed=42):
    """Simulate knife tip plant: C_th=2.60 J/K, R_th=40 K/W (@310C ~7.0W), L=60ms, Pmax=166W."""
    rng = random.Random(seed)
    dt = 0.02
    c_th = 2.60
    r_th = 39.5  # (310 - 30) / 7.1 W = 39.4 K/W
    p_max = 166.0
    t_amb = 30.0
    lag_steps = 3  # 60 ms

    if scenario == "cold":
        t_true = 50.0
        n_steps = 750  # 15 s
        set_fn = lambda k: 310.0
        load_fn = lambda k: 0.0
    elif scenario == "step250":
        t_true = 250.0
        n_steps = 600  # 12 s
        set_fn = lambda k: 250.0 if k < 50 else 310.0
        load_fn = lambda k: 0.0
    else:  # "load": steady 310C, 45W ground-plane contact for 4s (t=1..5s), then lift off
        t_true = 310.0
        n_steps = 450  # 9 s
        set_fn = lambda k: 310.0
        load_fn = lambda k: 45.0 if 50 <= k < 250 else 0.0

    # Plant state
    p_idle_init = (t_true - t_amb) / r_th
    p_queue = [p_idle_init] * lag_steps

    # Controller states
    i_state = p_idle_init / p_max * 1000.0 if scenario != "cold" else 0.0
    prev_meas = t_true
    dTdt_filt = 0.0
    t_hat = t_true
    q_hat = 0.0
    u_queue = [p_idle_init] * lag_steps
    # Simulated noise with realistic 50Hz/10Hz character (sigma ~ 0.55 C)
    ts, t_trues, t_meass, duties, q_hats = [], [], [], [], []

    for k in range(n_steps):
        t_sec = k * dt
        t_set = set_fn(k)
        q_load = load_fn(k)
        # Realistic measurement noise
        noise = rng.gauss(0.0, 0.45) + 0.35 * math.sin(2.0 * math.pi * 10.0 * t_sec)
        t_meas = t_true + noise
        err = t_set - t_meas

        dTdt_raw = (t_meas - prev_meas) / dt if k > 0 else 0.0
        prev_meas = t_meas

        if mode == "fast_pid":
            kp, ki, kd, tau_d = 50.0, 8.0, 8.0, 0.08
            alpha = dt / (tau_d + dt)
            dTdt_filt += alpha * (dTdt_raw - dTdt_filt)
            u_unsat = kp * err + i_state - kd * dTdt_filt
            u = max(0.0, min(1000.0, u_unsat))
            if not ((u_unsat > 1000.0 and err > 0.0) or (u_unsat < 0.0 and err < 0.0)):
                i_state = max(0.0, min(600.0, i_state + ki * err * dt))
        elif mode == "dob_ff":
            # 2-state Luenberger Thermal Observer (T_hat, q_hat) + P_ff + coast-ahead PD
            wn, zeta = 8.0, 0.85
            g1 = 2.0 * zeta * wn
            g2 = c_th * wn * wn
            p_applied = u_queue[0]
            p_loss_hat = max(0.0, (t_hat - t_amb) / r_th)
            e_obs = t_meas - t_hat
            t_hat_dot = (p_applied - p_loss_hat - q_hat) / c_th
            t_hat += (t_hat_dot + g1 * e_obs) * dt
            # Only integrate q_hat when not hard-ramping far from setpoint
            if abs(t_set - t_hat) < 35.0:
                q_hat = max(-15.0, min(145.0, q_hat - g2 * e_obs * dt))
            else:
                q_hat *= 0.92

            # Predict T 60ms ahead using model velocity t_hat_dot (zero-noise brake!)
            t_pred = t_hat + 0.06 * max(0.0, t_hat_dot)
            err_pred = t_set - t_pred

            # Feedforward: steady-state air loss + estimated boundary load q_hat
            p_ff = max(0.0, (t_set - t_amb) / r_th) + max(0.0, q_hat)
            u_ff = (p_ff / p_max) * 1000.0
            kp, kd = 42.0, 4.0
            u = max(0.0, min(1000.0, u_ff + kp * err_pred - kd * t_hat_dot))

        p_cmd = (u / 1000.0) * p_max
        u_queue = u_queue[1:] + [p_cmd]

        # Advance physical plant with 60 ms actuation lag
        p_del = p_queue[0]
        p_queue = p_queue[1:] + [p_cmd]
        t_true += ((p_del - (t_true - t_amb) / r_th - q_load) / c_th) * dt

        ts.append(t_sec)
        t_trues.append(t_true)
        t_meass.append(t_meas)
        duties.append(u / 10.0)
        q_hats.append(q_hat)

    return ts, t_trues, duties, q_hats


def main():
    print("=== 1. DOB Replay on Real Hardware Capture (tc22_joint50.csv) ===")
    rows, q_res = replay_dob_on_joint50()

    print("\n=== 2. Closed-Loop Simulation: Fast PID (50/8/8) vs DOB+FF ===")
    fig, axes = plt.subplots(2, 3, figsize=(15, 7.2), gridspec_kw={"height_ratios": [2, 1]})

    # Col 0: Real joint50 DOB replay (ground plane window 111..120s)
    t0 = rows[0]["ms"]
    t_j = [(r["ms"] - t0) / 1000.0 for r in rows]
    sel = [i for i, x in enumerate(t_j) if 111.0 <= x <= 120.5]
    axes[0, 0].plot([t_j[i] for i in sel], [rows[i]["raw_c"] for i in sel], color="#1f77b4", label="Measured raw_c")
    axes[0, 0].axhline(250.0, color="k", linestyle="--", linewidth=0.8)
    axes[0, 0].set_title("Real joint50 Ground-Plane Replay")
    axes[0, 0].set_ylabel("Temp (°C)")
    axes[0, 0].legend(fontsize=8)
    axes[0, 0].grid(True, alpha=0.3)

    axes[1, 0].plot([t_j[i] for i in sel], [rows[i]["power_w"] for i in sel], color="#2ca02c", label="Actual P (W)")
    axes[1, 0].plot([t_j[i] for i in sel], [q_res[8.0][i] for i in sel],
                    color="#d62728", label="Luenberger q_hat (ωn=8)")
    axes[1, 0].set_ylabel("Power / q_hat (W)")
    axes[1, 0].set_xlabel("Time (s)")
    axes[1, 0].legend(fontsize=8)
    axes[1, 0].grid(True, alpha=0.3)

    # Col 1: Sim Step 250 -> 310 C
    for mode, label, col in [("fast_pid", "Fast PID (50/8/8)", "#1f77b4"),
                             ("dob_ff",   "DOB + FF (τ=100ms)", "#d62728")]:
        ts, tr, du, _ = simulate_closed_loop(mode, "step250")
        post = [(t - 1.0, y) for t, y in zip(ts, tr) if t >= 1.0]
        t305 = next((t for t, y in post if y >= 305.0), 99.0)
        pk = max(y for _, y in post)
        print(f"  Step 250->310 [{label:<18s}]: t305={t305:.2f}s, peak={pk:.1f}C (+{pk-310:.1f}C)")
        axes[0, 1].plot([t - 1.0 for t in ts], tr, label=f"{label} (305@{t305:.2f}s, +{pk-310:.1f}C)", color=col, linewidth=1.4)
        axes[1, 1].plot([t - 1.0 for t in ts], du, color=col, linewidth=1.2)
    axes[0, 1].axhline(310.0, color="k", linestyle="--", linewidth=0.8)
    axes[0, 1].set_xlim(-0.5, 6.0)
    axes[1, 1].set_xlim(-0.5, 6.0)
    axes[0, 1].set_title("Sim Step 250 → 310 °C")
    axes[0, 1].legend(fontsize=8)
    axes[0, 1].grid(True, alpha=0.3)
    axes[1, 1].set_ylabel("Duty (%)")
    axes[1, 1].set_xlabel("Time Since Step (s)")
    axes[1, 1].grid(True, alpha=0.3)

    # Col 2: Sim 45W Ground-Plane Load (t=1..5s) + Lift-off
    for mode, label, col in [("fast_pid", "Fast PID (50/8/8)", "#1f77b4"),
                             ("dob_ff",   "DOB + FF (τ=100ms)", "#d62728")]:
        ts, tr, du, qh = simulate_closed_loop(mode, "load")
        dip = min(y for t, y in zip(ts, tr) if 1.0 <= t <= 5.0) - 310.0
        ov = max(y for t, y in zip(ts, tr) if t >= 5.0) - 310.0
        print(f"  45W Load      [{label:<18s}]: dip={dip:+.2f}C, lift-off overshoot={ov:+.2f}C")
        axes[0, 2].plot(ts, tr, label=f"{label} (dip {dip:.1f}C, ov +{ov:.1f}C)", color=col, linewidth=1.4)
        axes[1, 2].plot(ts, du, color=col, linewidth=1.2)
    axes[0, 2].axvspan(1.0, 5.0, color="orange", alpha=0.12, label="45 W load")
    axes[1, 2].axvspan(1.0, 5.0, color="orange", alpha=0.12)
    axes[0, 2].axhline(310.0, color="k", linestyle="--", linewidth=0.8)
    axes[0, 2].set_title("Sim 45 W Ground-Plane Contact & Lift-Off")
    axes[0, 2].legend(fontsize=8)
    axes[0, 2].grid(True, alpha=0.3)
    axes[1, 2].set_xlabel("Time (s)")
    axes[1, 2].grid(True, alpha=0.3)

    fig.tight_layout()
    for p in (ANA / "sim_dob_validation.png", ART / "sim_dob_validation.png"):
        fig.savefig(p, dpi=150, bbox_inches="tight")
    plt.close(fig)
    print("\nSaved sim_dob_validation.png")


if __name__ == "__main__":
    main()
