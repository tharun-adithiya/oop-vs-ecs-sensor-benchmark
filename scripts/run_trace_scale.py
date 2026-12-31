#!/usr/bin/env python3
"""
Multi-launch pinned runner for `sensor_bench --mode trace_scale`.
Follows run_hardened_bench.py: core 3, SMT sibling 9, env guard, per-launch pipeline
order seed, mpstat sibling check, metadata JSON per run. Output goes to results_phase2/.

Tiers: R <= 1000 runs 10 launches (p50, IQR, p99); R >= 3500 runs 5 launches
(p50 and IQR only). Launch j (from 0) starts at trace window floor(j * 6000 / launches).
"""
import argparse
import json
import sys
from pathlib import Path

import numpy as np
import pandas as pd

from run_hardened_bench import bootstrap_ratio_ci, check_env, run_with_mpstat

TRACE_WINDOWS = 6000
REPLICAS = [1, 10, 100, 1000, 3500, 7000]
LARGE_R = 3500
BRANCH_COLS = ["br_high_gt450", "br_low_lt50", "br_mid", "br_spike", "br_stale"]
CELL_COLS = ["env_valid", "workload_origin", "window_order", "replicas", "num_sensors",
             "frames_per_tick", "workload", "stage", "timed_unit", "windows_per_sample"]


def summarize(full_df):
    rows = []
    for cell_key, cell_df in full_df.groupby(CELL_COLS, dropna=False):
        cell = dict(zip(CELL_COLS, cell_key))
        base = cell_df[cell_df["pipeline"] == "OOP_Encapsulated"]["per_window_ns"].values
        for (pipe, disp), p_df in cell_df.groupby(["pipeline", "display_name"]):
            vals = p_df["per_window_ns"].values
            wps = cell["windows_per_sample"]
            p99 = pd.to_numeric(p_df["p99_ns"], errors="coerce").dropna().values
            ratio, lo, hi = bootstrap_ratio_ci(base, vals)
            rec = dict(cell)
            rec.update({
                "pipeline": pipe,
                "display_name": disp,
                "launches": len(p_df),
                "samples_per_launch": int(p_df["samples"].median()),
                "median_per_window_ns": float(np.median(vals)),
                "iqr_across_launches_ns": float(np.percentile(vals, 75) - np.percentile(vals, 25)),
                "median_within_iqr_per_window_ns": float(np.median(p_df["iqr_ns"].values)) / wps,
                "median_p99_per_window_ns": (float(np.median(p99)) / wps
                                             if len(p99) and cell["replicas"] < LARGE_R else np.nan),
                "speedup_vs_encap": ratio,
                "speedup_ci95_lo": lo,
                "speedup_ci95_hi": hi,
                "active_fraction": float(p_df["active_fraction"].mean()),
                "noisy_launches": int(((p_df["noisy_flag"] + p_df["sibling_noisy"]) > 0).sum()),
                "max_steady_allocs": int(p_df["steady_allocs"].max()),
                "max_nivcsw": int(p_df["nivcsw"].max()),
                "max_majflt": int(p_df["majflt"].max()),
            })
            rec.update({c: float(p_df[c].mean()) for c in BRANCH_COLS})
            rows.append(rec)
    return pd.DataFrame(rows)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--bin", default="build/sensor_bench")
    ap.add_argument("--trace", default="traces/ego_clean.candump")
    ap.add_argument("--replicas", type=int, nargs="+", default=REPLICAS)
    ap.add_argument("--launches", type=int, default=0, help="override the tier's launch count")
    ap.add_argument("--core", type=int, default=3)
    ap.add_argument("--sibling", type=int, default=9)
    ap.add_argument("--quick", action="store_true")
    ap.add_argument("--force-env", action="store_true")
    ap.add_argument("--out-dir", default="results_phase2")
    args = ap.parse_args()

    env_info = check_env(args.core, args.sibling)
    print(f"Environment: {env_info}")
    if not env_info["env_valid"] and not args.force_env:
        print(f"[ENV_GUARD] Refusing to run: {env_info['env_guard_reasons']}. "
              "Pass --force-env to mark results INVALID.", file=sys.stderr)
        return 2

    out_dir = Path(args.out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    launch_dfs, launch_logs = [], []
    for replicas in args.replicas:
        launches = args.launches or (5 if replicas >= LARGE_R else 10)
        for r in range(1, launches + 1):
            start = (r - 1) * TRACE_WINDOWS // launches
            csv_path = out_dir / f"trace_scale_R{replicas}_run{r}.csv"
            cmd = ["taskset", "-c", str(args.core), args.bin,
                   "--mode", "trace_scale", "--trace", args.trace,
                   "--replicas", str(replicas), "--start-window", str(start),
                   "--run-id", str(r), "--order-seed", str(1000 + r * 7919),
                   "--out", str(csv_path)]
            if args.quick:
                cmd.append("--quick")
            if args.force_env:
                cmd.append("--force-env")
            rc, elapsed, sib_busy = run_with_mpstat(cmd, args.core, args.sibling)
            if rc != 0:
                print(f"R={replicas} launch {r} failed with exit {rc}", file=sys.stderr)
                return rc
            noisy = sib_busy > 5.0
            print(f"[R={replicas} launch {r}/{launches}] start_window={start} elapsed={elapsed:.1f}s "
                  f"sibling_max_busy={sib_busy:.2f}%" + (" [NOISY_SIBLING]" if noisy else ""))
            df = pd.read_csv(csv_path)
            if not env_info["env_valid"]:
                df["env_valid"] = "INVALID"
            df["sibling_busy_pct"] = sib_busy
            df["sibling_noisy"] = int(noisy)
            launch_dfs.append(df)
            launch_logs.append({"replicas": replicas, "run_id": r, "start_window": start,
                                "elapsed_s": elapsed, "sibling_max_busy_pct": sib_busy,
                                "sibling_noisy": noisy})

    full_df = pd.concat(launch_dfs, ignore_index=True)
    raw_out = out_dir / "trace_scale_all_launches.csv"
    full_df.to_csv(raw_out, index=False)
    summary_df = summarize(full_df)
    summary_out = out_dir / "trace_scale_summary.csv"
    summary_df.to_csv(summary_out, index=False)
    meta = {"environment": env_info, "mode": "trace_scale", "replicas": args.replicas,
            "core": args.core, "sibling": args.sibling, "quick": args.quick, "trace": args.trace,
            "launch_logs": launch_logs, "raw_csv": str(raw_out), "summary_csv": str(summary_out)}
    (out_dir / "trace_scale_summary.meta.json").write_text(json.dumps(meta, indent=2))
    print(f"Saved {raw_out} ({len(full_df)} rows) and {summary_out} ({len(summary_df)} rows)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
