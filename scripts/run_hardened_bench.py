#!/usr/bin/env python3
"""
Multi-launch pinned runner for SensorLayoutBenchmark.
- Runs >=5 separate process launches per mode on logical CPU 3 (taskset -c 3)
- Interleaves/randomizes pipeline execution order per launch (--order-seed)
- Monitors SMT sibling CPU 9 with mpstat -P 3,9 to flag sibling interference
- Computes median-of-medians and 1000-resample bootstrap 95% CIs on speedup ratios
"""
import argparse
import json
import os
import subprocess
import sys
import time
from pathlib import Path
import numpy as np
import pandas as pd


def check_env(core=3, sibling=9):
    info = {}
    for key, path in [
        ("governor", f"/sys/devices/system/cpu/cpu{core}/cpufreq/scaling_governor"),
        ("sibling_governor", f"/sys/devices/system/cpu/cpu{sibling}/cpufreq/scaling_governor"),
        ("smt_active", "/sys/devices/system/cpu/smt/active"),
        ("boost", "/sys/devices/system/cpu/cpufreq/boost"),
        ("thp", "/sys/kernel/mm/transparent_hugepage/enabled"),
        ("perf_paranoid", "/proc/sys/kernel/perf_event_paranoid"),
    ]:
        try:
            info[key] = Path(path).read_text().strip()
        except OSError:
            info[key] = "unknown"

    # Measure 1-second pre-run idle on SMT sibling via mpstat -P core,sibling
    sib_busy = 0.0
    try:
        res = subprocess.run(
            ["mpstat", "-P", f"{core},{sibling}", "1", "1"],
            capture_output=True, text=True, check=False
        )
        for line in res.stdout.splitlines():
            parts = line.split()
            if len(parts) >= 12 and parts[1] == str(sibling):
                sib_busy = max(sib_busy, 100.0 - float(parts[-1]))
    except Exception:
        sib_busy = 100.0
    info["pre_run_sibling_busy_pct"] = round(sib_busy, 2)

    reasons = []
    if info["governor"] != "performance":
        reasons.append(f"governor={info['governor']} (expected performance)")
    try:
        if int(info["perf_paranoid"]) > 1:
            reasons.append(f"perf_event_paranoid={info['perf_paranoid']} (expected <= 1)")
    except ValueError:
        reasons.append(f"perf_event_paranoid={info['perf_paranoid']} (unparseable)")
    if sib_busy > 5.0:
        reasons.append(f"SMT sibling CPU {sibling} busy={sib_busy:.2f}% (> 5%)")

    info["env_valid"] = (len(reasons) == 0)
    info["env_guard_reasons"] = reasons
    return info


def run_with_mpstat(cmd, core=3, sibling=9):
    mp_cmd = ["mpstat", "-P", f"{core},{sibling}", "1"]
    mp_proc = subprocess.Popen(mp_cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    t0 = time.monotonic()
    res = subprocess.run(cmd, check=False)
    elapsed = time.monotonic() - t0
    mp_proc.terminate()
    try:
        mp_out, _ = mp_proc.communicate(timeout=3)
    except subprocess.TimeoutExpired:
        mp_proc.kill()
        mp_out, _ = mp_proc.communicate()

    sibling_max_busy = 0.0
    for line in mp_out.splitlines():
        parts = line.split()
        if len(parts) >= 12 and parts[1] == str(sibling):
            try:
                idle = float(parts[-1])
                sibling_max_busy = max(sibling_max_busy, 100.0 - idle)
            except ValueError:
                pass
    return res.returncode, elapsed, sibling_max_busy


def bootstrap_ratio_ci(base_vals, cand_vals, n_boot=1000, seed=42):
    rng = np.random.default_rng(seed)
    b = np.asarray(base_vals, dtype=float)
    c = np.asarray(cand_vals, dtype=float)
    if len(b) == 0 or len(c) == 0 or np.median(c) <= 0.0:
        return (float("nan"), float("nan"), float("nan"))
    med_ratio = float(np.median(b) / np.median(c))
    if len(b) == 1 and len(c) == 1:
        return (med_ratio, med_ratio, med_ratio)
    ratios = []
    for _ in range(n_boot):
        sb = rng.choice(b, size=len(b), replace=True)
        sc = rng.choice(c, size=len(c), replace=True)
        mc = np.median(sc)
        if mc > 0:
            ratios.append(np.median(sb) / mc)
    if not ratios:
        return (med_ratio, med_ratio, med_ratio)
    lo, hi = np.percentile(ratios, [2.5, 97.5])
    return (med_ratio, float(lo), float(hi))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bin", default="build/sensor_bench")
    ap.add_argument("--mode", default="all", choices=[
        "all", "regime", "tail", "churn", "churn_low", "branch", "cold",
        "bridge", "headroom", "hybrid_breakdown", "heap_bimodality", "vehicle_scale"
    ])
    ap.add_argument("--launches", type=int, default=10)
    ap.add_argument("--core", type=int, default=3)
    ap.add_argument("--sibling", type=int, default=9)
    ap.add_argument("--quick", action="store_true")
    ap.add_argument("--force-env", action="store_true")
    ap.add_argument("--appendix-stress", action="store_true")
    ap.add_argument("--headroom-pct", type=float, default=10.0)
    ap.add_argument("--heap-state", default="", choices=["", "fresh", "aged", "both"])
    ap.add_argument("--out-dir", default="results_hardened")
    args = ap.parse_args()

    out_dir = Path(args.out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    env_info = check_env(args.core, args.sibling)
    print(f"Environment: {env_info}")
    if not env_info["env_valid"] and not args.force_env:
        print(f"[ENV_GUARD] Refusing to run: {env_info['env_guard_reasons']}. Pass --force-env to mark results INVALID.", file=sys.stderr)
        return 2

    launch_dfs = []
    launch_logs = []
    # For heap_bimodality with both states (default), run fresh & aged in separate launches
    # so "fresh" always starts with an unfragmented glibc ptmalloc heap.
    heap_states_to_run = (
        ["fresh", "aged"]
        if (args.mode == "heap_bimodality" and args.heap_state in ("", "both"))
        else ([args.heap_state] if args.heap_state else [""])
    )
    for r in range(1, args.launches + 1):
        for hstate in heap_states_to_run:
            suffix = f"_{hstate}" if (args.mode == "heap_bimodality" and hstate) else ""
            csv_path = out_dir / f"{args.mode}{suffix}_run{r}.csv"
            cmd = [
                "taskset", "-c", str(args.core),
                args.bin,
                "--mode", args.mode,
                "--run-id", str(r),
                "--order-seed", str(1000 + r * 7919),
                "--out", str(csv_path),
            ]
            if args.headroom_pct != 10.0:
                cmd.extend(["--headroom-pct", str(args.headroom_pct)])
            if hstate:
                cmd.extend(["--heap-state", hstate])
            if args.appendix_stress:
                cmd.append("--appendix-stress")
            if args.quick:
                cmd.append("--quick")
            if args.force_env:
                cmd.append("--force-env")
            rc, elapsed, sib_busy = run_with_mpstat(cmd, args.core, args.sibling)
            if rc != 0:
                print(f"Launch {r}{suffix} failed with exit {rc}", file=sys.stderr)
                return rc
            sib_noisy = sib_busy > 5.0
            print(f"[Launch {r}/{args.launches}{suffix}] elapsed={elapsed:.2f}s, sibling_cpu{args.sibling}_max_busy={sib_busy:.2f}%"
                  + (" [NOISY_SIBLING]" if sib_noisy else ""))
            df = pd.read_csv(csv_path)
            if not env_info["env_valid"]:
                df["env_valid"] = "INVALID"
            df["sibling_busy_pct"] = sib_busy
            df["sibling_noisy"] = int(sib_noisy)
            launch_dfs.append(df)
            launch_logs.append({"run_id": r, "heap_state": hstate, "elapsed_s": elapsed, "sibling_max_busy_pct": sib_busy, "sibling_noisy": sib_noisy})

    full_df = pd.concat(launch_dfs, ignore_index=True)
    raw_out = out_dir / f"{args.mode}_all_launches.csv"
    full_df.to_csv(raw_out, index=False)

    # Aggregate median-of-medians + bootstrap 95% CI on speedup vs OOP_Encapsulated
    group_cols = [
        "env_valid", "pipeline", "display_name", "workload", "stage", "mapping_mode",
        "traffic_mode", "num_sensors", "frames_per_tick", "implied_channel_hz",
        "density_pct", "churn_pct", "cold_cache"
    ]
    cell_cols = [c for c in group_cols if c not in ("pipeline", "display_name")]

    rows = []
    for cell_key, cell_df in full_df.groupby(cell_cols, dropna=False):
        base_df = cell_df[cell_df["pipeline"] == "OOP_Encapsulated"]
        base_p50s = base_df["p50_ns"].values

        for (pipe, disp), p_df in cell_df.groupby(["pipeline", "display_name"]):
            p50s = p_df["p50_ns"].values
            iqrs = p_df["iqr_ns"].values
            p99_vals = pd.to_numeric(p_df["p99_ns"], errors="coerce").dropna().values
            ratio, ci_lo, ci_hi = bootstrap_ratio_ci(base_p50s, p50s)
            rec = dict(zip(cell_cols, cell_key))
            rec.update({
                "pipeline": pipe,
                "display_name": disp,
                "launches": len(p_df),
                "batched": int(p_df["batched"].max()),
                "samples_per_launch": int(p_df["samples"].median()),
                "median_p50_ns": float(np.median(p50s)),
                "iqr_across_launches_ns": float(np.percentile(p50s, 75) - np.percentile(p50s, 25)),
                "median_within_iqr_ns": float(np.median(iqrs)),
                "median_p99_ns": float(np.median(p99_vals)) if len(p99_vals) > 0 else np.nan,
                "speedup_vs_encap": ratio,
                "speedup_ci95_lo": ci_lo,
                "speedup_ci95_hi": ci_hi,
                "noisy_launches": int(p_df["noisy_flag"].sum() + p_df["sibling_noisy"].sum()),
                "max_nivcsw": int(p_df["nivcsw"].max()),
                "max_majflt": int(p_df["majflt"].max()),
            })
            rows.append(rec)

    summary_df = pd.DataFrame(rows)
    summary_out = out_dir / f"{args.mode}_summary.csv"
    summary_df.to_csv(summary_out, index=False)

    meta_summary = {
        "environment": env_info,
        "mode": args.mode,
        "launches": args.launches,
        "core": args.core,
        "sibling": args.sibling,
        "quick": args.quick,
        "launch_logs": launch_logs,
        "raw_csv": str(raw_out),
        "summary_csv": str(summary_out),
    }
    (out_dir / f"{args.mode}_summary.meta.json").write_text(json.dumps(meta_summary, indent=2))
    print(f"Saved {raw_out} ({len(full_df)} rows) and {summary_out} ({len(summary_df)} rows)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
