#!/usr/bin/env python3
"""
Manual --legacy regression check against results_baseline/baseline_crossover_r{1,2,3}.csv.
Enforces environment guard (governor=performance, paranoid<=1, CPU 9 idle) unless --force-env.
Interleaves baseline and new --legacy runs across repetitions and reports per-row spreads.
Per-row tolerance = max(5%, 3 * observed baseline spread).
Rows whose baseline spread exceeds 5% are reported as NOISY (not pass/fail).
"""
import argparse
import json
import subprocess
import sys
from pathlib import Path
import numpy as np
import pandas as pd


def check_env(core=3, sibling=9):
    reasons = []
    gov = "unknown"
    paranoid = "unknown"
    try:
        gov = Path(f"/sys/devices/system/cpu/cpu{core}/cpufreq/scaling_governor").read_text().strip()
        if gov != "performance":
            reasons.append(f"governor={gov} (expected performance)")
    except OSError:
        reasons.append("governor=unknown")
    try:
        paranoid = Path("/proc/sys/kernel/perf_event_paranoid").read_text().strip()
        if int(paranoid) > 1:
            reasons.append(f"perf_event_paranoid={paranoid} (expected <= 1)")
    except (OSError, ValueError):
        reasons.append(f"perf_event_paranoid={paranoid}")

    sib_busy = 0.0
    try:
        res = subprocess.run(["mpstat", "-P", f"{core},{sibling}", "1", "1"],
                             capture_output=True, text=True, check=False)
        for line in res.stdout.splitlines():
            parts = line.split()
            if len(parts) >= 12 and parts[1] == str(sibling):
                sib_busy = max(sib_busy, 100.0 - float(parts[-1]))
    except Exception:
        sib_busy = 100.0
    if sib_busy > 5.0:
        reasons.append(f"SMT sibling CPU {sibling} busy={sib_busy:.2f}% (> 5%)")
    return {"ok": len(reasons) == 0, "governor": gov, "paranoid": paranoid, "sibling_busy_pct": sib_busy, "reasons": reasons}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bin", default="build/sensor_bench")
    ap.add_argument("--baseline-dir", default="results_baseline")
    ap.add_argument("--live-baseline-bin", default=str(Path.home() / "baseline-build/build/sensor_bench"))
    ap.add_argument("--reps", type=int, default=3)
    ap.add_argument("--core", type=int, default=3)
    ap.add_argument("--sibling", type=int, default=9)
    ap.add_argument("--force-env", action="store_true")
    ap.add_argument("--out", default="/tmp/legacy_regression_check.csv")
    args = ap.parse_args()

    env = check_env(args.core, args.sibling)
    print(f"Env check: {env}")
    if not env["ok"] and not args.force_env:
        print(f"[ENV_GUARD] Refusing to run: {env['reasons']}. Pass --force-env to mark INVALID.", file=sys.stderr)
        return 2

    bdir = Path(args.baseline_dir)
    base_dfs = [pd.read_csv(bdir / f"baseline_crossover_r{i}.csv") for i in (1, 2, 3)]
    base = base_dfs[0][["pipeline", "workload", "num_sensors", "num_frames"]].copy()
    for i, d in enumerate(base_dfs, 1):
        base[f"b{i}"] = d["p50_total_ns"]
    base["b_mean"] = base[["b1", "b2", "b3"]].mean(axis=1)
    base["b_spread_pct"] = ((base[["b1", "b2", "b3"]].max(axis=1) - base[["b1", "b2", "b3"]].min(axis=1)) / base["b_mean"]) * 100.0

    # Interleave live baseline and new --legacy runs
    new_runs = []
    live_runs = []
    use_live = Path(args.live_baseline_bin).exists()
    for r in range(1, args.reps + 1):
        if use_live:
            live_csv = f"/tmp/legacy_interleave_base_r{r}.csv"
            with open(live_csv, "w") as fp:
                subprocess.run(["taskset", "-c", str(args.core), args.live_baseline_bin], stdout=fp, check=True)
            live_runs.append(pd.read_csv(live_csv))

        new_csv = f"/tmp/legacy_interleave_new_r{r}.csv"
        cmd = ["taskset", "-c", str(args.core), args.bin, "--legacy", "--out", new_csv]
        if args.force_env:
            cmd.append("--force-env")
        subprocess.run(cmd, check=True)
        new_runs.append(pd.read_csv(new_csv))

    cur = new_runs[0][["pipeline", "workload", "num_sensors", "num_frames"]].copy()
    for i, d in enumerate(new_runs, 1):
        cur[f"n{i}"] = d["p50_total_ns"]
    cur["new_median_ns"] = cur[[f"n{i}" for i in range(1, args.reps + 1)]].median(axis=1)
    cur["new_spread_pct"] = (
        (cur[[f"n{i}" for i in range(1, args.reps + 1)]].max(axis=1) - cur[[f"n{i}" for i in range(1, args.reps + 1)]].min(axis=1))
        / cur["new_median_ns"]
    ) * 100.0

    if use_live:
        for i, d in enumerate(live_runs, 1):
            cur[f"live_b{i}"] = d["p50_total_ns"]
        cur["live_b_median_ns"] = cur[[f"live_b{i}" for i in range(1, args.reps + 1)]].median(axis=1)

    merged = base.merge(cur, on=["pipeline", "workload", "num_sensors", "num_frames"], how="inner")
    merged["env_valid"] = "VALID" if env["ok"] else "INVALID"
    merged["diff_vs_saved_pct"] = (merged["new_median_ns"] - merged["b_mean"]).abs() / merged["b_mean"] * 100.0
    if use_live:
        merged["diff_vs_live_pct"] = (merged["new_median_ns"] - merged["live_b_median_ns"]).abs() / merged["live_b_median_ns"] * 100.0
    merged["tol_pct"] = merged["b_spread_pct"].apply(lambda s: max(5.0, 3.0 * s))

    def classify(r):
        if r["b_spread_pct"] > 5.0:
            return "NOISY"
        if r["diff_vs_saved_pct"] > r["tol_pct"]:
            return "FAIL"
        return "PASS"

    merged["status"] = merged.apply(classify, axis=1)
    merged.to_csv(args.out, index=False)
    Path(args.out + ".meta.json").write_text(json.dumps({"env": env, "reps": args.reps, "live_baseline": use_live}, indent=2))

    counts = merged["status"].value_counts().to_dict()
    print(f"Checked {len(merged)} rows (interleaved {args.reps}x): {counts}")
    for _, r in merged[merged["status"] == "NOISY"].iterrows():
        print(f"  [NOISY] {r['pipeline']} {r['workload']} N={int(r['num_sensors'])}: "
              f"base_spread={r['b_spread_pct']:.2f}% new_spread={r['new_spread_pct']:.2f}% "
              f"diff_saved={r['diff_vs_saved_pct']:.2f}%"
              + (f" diff_live={r['diff_vs_live_pct']:.2f}%" if use_live else ""))
    for _, r in merged[merged["status"] == "FAIL"].iterrows():
        print(f"  [FAIL]  {r['pipeline']} {r['workload']} N={int(r['num_sensors'])}: "
              f"saved_base={r['b_mean']:.1f}ns new_med={r['new_median_ns']:.1f}ns "
              f"diff_saved={r['diff_vs_saved_pct']:.2f}% > tol={r['tol_pct']:.2f}% "
              f"(new_spread={r['new_spread_pct']:.2f}%"
              + (f", live_base={r['live_b_median_ns']:.1f}ns diff_live={r['diff_vs_live_pct']:.2f}%" if use_live else "") + ")",
              file=sys.stderr)

    return 1 if counts.get("FAIL", 0) > 0 else 0


if __name__ == "__main__":
    sys.exit(main())
