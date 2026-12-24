#!/usr/bin/env python3
"""
Manual --legacy regression check against results_baseline/baseline_crossover_r{1,2,3}.csv.
Per-row tolerance = max(5%, 3 * observed baseline spread).
Rows whose baseline spread exceeds 5% are reported as NOISY (not pass/fail).
"""
import argparse
import subprocess
import sys
from pathlib import Path
import pandas as pd


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bin", default="build/sensor_bench")
    ap.add_argument("--baseline-dir", default="results_baseline")
    ap.add_argument("--live-baseline-bin", default="", help="Optional unmodified baseline binary to run live under same governor")
    ap.add_argument("--core", type=int, default=3)
    ap.add_argument("--out", default="/tmp/legacy_regression_check.csv")
    args = ap.parse_args()

    try:
        gov = Path(f"/sys/devices/system/cpu/cpu{args.core}/cpufreq/scaling_governor").read_text().strip()
    except OSError:
        gov = "unknown"
    print(f"Current CPU{args.core} governor: {gov}")

    bdir = Path(args.baseline_dir)
    base_dfs = [pd.read_csv(bdir / f"baseline_crossover_r{i}.csv") for i in (1, 2, 3)]
    base = base_dfs[0][["pipeline", "workload", "num_sensors", "num_frames"]].copy()
    for i, d in enumerate(base_dfs, 1):
        base[f"b{i}"] = d["p50_total_ns"]
    base["b_mean"] = base[["b1", "b2", "b3"]].mean(axis=1)
    base["b_spread_pct"] = ((base[["b1", "b2", "b3"]].max(axis=1) - base[["b1", "b2", "b3"]].min(axis=1)) / base["b_mean"]) * 100.0

    if args.live_baseline_bin:
        live_out = "/tmp/live_baseline_check.csv"
        lcmd = ["taskset", "-c", str(args.core), args.live_baseline_bin]
        print("Running live baseline:", " ".join(lcmd))
        with open(live_out, "w") as fp:
            subprocess.run(lcmd, stdout=fp, check=True)
        live_df = pd.read_csv(live_out)
        base["b_mean"] = live_df["p50_total_ns"]

    cmd = ["taskset", "-c", str(args.core), args.bin, "--legacy", "--out", args.out]
    print("Running:", " ".join(cmd))
    subprocess.run(cmd, check=True)
    cur = pd.read_csv(args.out)

    merged = base.merge(cur, on=["pipeline", "workload", "num_sensors", "num_frames"], how="inner")
    if len(merged) != len(base):
        print(f"[FAIL] Row count mismatch: expected {len(base)}, got {len(merged)}", file=sys.stderr)
        return 1

    failures = []
    noisy_rows = []
    for _, r in merged.iterrows():
        diff_pct = abs(r["p50_total_ns"] - r["b_mean"]) / r["b_mean"] * 100.0
        tol_pct = max(5.0, 3.0 * r["b_spread_pct"])
        if r["b_spread_pct"] > 5.0:
            noisy_rows.append((r["pipeline"], r["workload"], int(r["num_sensors"]), r["b_spread_pct"], diff_pct))
        elif diff_pct > tol_pct:
            failures.append((r["pipeline"], r["workload"], int(r["num_sensors"]), r["b_mean"], r["p50_total_ns"], diff_pct, tol_pct))

    print(f"Checked {len(merged)} rows: {len(noisy_rows)} NOISY (baseline spread > 5%), {len(failures)} FAILED.")
    for item in noisy_rows:
        print(f"  [NOISY] {item[0]} {item[1]} N={item[2]}: baseline_spread={item[3]:.2f}%, diff={item[4]:.2f}%")
    for item in failures:
        print(f"  [FAIL]  {item[0]} {item[1]} N={item[2]}: base={item[3]:.1f}ns cur={item[4]:.1f}ns diff={item[5]:.2f}% > tol={item[6]:.2f}%", file=sys.stderr)

    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
