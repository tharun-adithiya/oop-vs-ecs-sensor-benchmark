#!/usr/bin/env python3
"""Regenerates Fig 4 (warm vs cold cache regime + Zen 3 ROI PMU counters) strictly from CSV files."""
import argparse
from pathlib import Path
import numpy as np
import pandas as pd
import matplotlib.pyplot as plt


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dir", default="results_hardened")
    ap.add_argument("--perf-csv", default=None)
    ap.add_argument("--out-dir", default=".")
    args = ap.parse_args()

    rdir = Path(args.dir)
    odir = Path(args.out_dir)
    odir.mkdir(parents=True, exist_ok=True)
    perf_path = Path(args.perf_csv) if args.perf_csv else (rdir / "pmu_roi.csv")

    perf_df = pd.read_csv(perf_path)
    perf_df = perf_df[perf_df["env_valid"] == "VALID"]
    cold_df = pd.read_csv(rdir / "cold_summary.csv")
    cold_df = cold_df[cold_df["env_valid"] == "VALID"]

    plt.rcParams.update({
        "font.size": 9.5,
        "axes.titlesize": 10.5,
        "axes.labelsize": 9.5,
        "legend.fontsize": 8.0,
        "figure.dpi": 300,
    })

    fig, (ax1, ax2) = plt.subplots(1, 2, figsize=(12.2, 4.3))

    # Panel (a): Cold-cache vs Warm-cache branch-heavy latency across N={10k, 50k, 250k}
    branch_warm = pd.read_csv(rdir / "branch_summary.csv")
    branch_warm = branch_warm[branch_warm["env_valid"] == "VALID"]
    cold_b = cold_df[cold_df["workload"] == "branch_heavy"]

    ns = [10000, 50000, 250000]
    x = np.arange(len(ns))
    w = 0.19
    series = [
        ("OOP_Encapsulated",   branch_warm, "OOP Encap (Warm)", "#ff7f0e", "-"),
        ("Manual_SoA_HotCold", branch_warm, "Manual SoA (Warm)", "#2ca02c", "-"),
        ("OOP_Encapsulated",   cold_b,      "OOP Encap (Cold 64MB)", "#d62728", "//"),
        ("ECS_EnTT",           cold_b,      "ECS EnTT (Cold 64MB)", "#1f77b4", "//"),
    ]
    for idx, (pipe, src_df, lbl, color, hatch) in enumerate(series):
        vals = []
        for n in ns:
            r = src_df[(src_df["pipeline"] == pipe) & (src_df["num_sensors"] == n)]
            vals.append(r["median_p50_ns"].values[0] / 1000.0 if not r.empty else 0.0)
        ax1.bar(x + (idx - 1.5) * w, vals, width=w, label=lbl, color=color, hatch=hatch, edgecolor="black", linewidth=0.4)

    ax1.set_yscale("log")
    ax1.set_xticks(x)
    ax1.set_xticklabels([f"N={n//1000}k" for n in ns])
    ax1.set_ylabel("Median Latency p50 (µs, log)")
    ax1.set_title("(a) Branch-Heavy Latency: Warm vs. Cold Cache (64 MiB Flush)")
    ax1.grid(True, axis="y", which="both", linestyle=":", alpha=0.5)
    ax1.legend(loc="upper left", frameon=True)

    # Panel (b): Zen 3 ROI PMU Cache Misses per visit at N=250k (Fusion)
    f250 = perf_df[(perf_df["workload"] == "fusion") & (perf_df["cache_mode"] == "warm") & (perf_df["num_sensors"] == 250000)]
    metrics = [
        ("l1d_load_misses",     "L1d Load\nMisses / Visit"),
        ("l2_demand_dc_misses", "L2 Demand DC\nMisses / Visit"),
        ("l3_miss_dram_fills",  "Local DRAM\nFills / Visit"),
        ("dtlb_load_misses",    "dTLB Load\nMisses / Visit"),
    ]
    x2 = np.arange(len(metrics))
    w2 = 0.25
    for idx, (pipe, lbl, color) in enumerate([
        ("OOP_Encapsulated",   "OOP Encapsulated", "#ff7f0e"),
        ("Manual_SoA_HotCold", "Manual SoA hot/cold", "#2ca02c"),
        ("ECS_EnTT",           "ECS (EnTT)", "#1f77b4"),
    ]):
        row = f250[f250["pipeline"] == pipe]
        if not row.empty:
            visits = float(row["samples"].values[0] * row["num_sensors"].values[0])
            vals = [float(row[col].values[0]) / visits for col, _ in metrics]
            ipc = float(row["ipc"].values[0])
        else:
            vals = [0.0] * len(metrics)
            ipc = 0.0
        ax2.bar(x2 + (idx - 1.0) * w2, vals, width=w2, label=f"{lbl} (IPC {ipc:.2f})", color=color)

    ax2.set_xticks(x2)
    ax2.set_xticklabels([m[1] for m in metrics])
    ax2.set_ylabel("Hardware Events per Channel Visit")
    ax2.set_title("(b) Zen 3 ROI PMU Misses per Visit (Fusion, N = 250,000)")
    ax2.grid(True, axis="y", linestyle=":", alpha=0.5)
    ax2.legend(loc="upper right", frameon=True)

    plt.tight_layout()
    plt.savefig(odir / "fig4_branch_cache_regime.png", dpi=300)
    plt.savefig(odir / "fig4_branch_cache_regime.pdf")
    plt.close(fig)
    print("Saved fig4_branch_cache_regime.{png,pdf}")


if __name__ == "__main__":
    main()
