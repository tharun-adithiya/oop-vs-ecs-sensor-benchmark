#!/usr/bin/env python3
"""Regenerates crossover (Fig 1) and tail-latency/jitter (Fig 2) figures from CSV only."""
import argparse
from pathlib import Path
import pandas as pd
import matplotlib.pyplot as plt


STYLES = {
    "OOP_Polymorphic":    {"color": "#d62728", "marker": "s", "ls": "--", "label": "OOP Polymorphic (unique_ptr)"},
    "OOP_Encapsulated":   {"color": "#ff7f0e", "marker": "^", "ls": "-",  "label": "OOP Encapsulated (AoS)"},
    "Manual_SoA_HotCold": {"color": "#2ca02c", "marker": "D", "ls": "-.", "label": "Manual SoA hot/cold"},
    "ECS_EnTT":           {"color": "#1f77b4", "marker": "o", "ls": "-",  "label": "ECS (EnTT)"},
}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dir", default="results_hardened")
    ap.add_argument("--out-dir", default=".")
    args = ap.parse_args()

    rdir = Path(args.dir)
    odir = Path(args.out_dir)
    odir.mkdir(parents=True, exist_ok=True)

    plt.rcParams.update({
        "font.size": 10,
        "axes.titlesize": 11,
        "axes.labelsize": 10,
        "legend.fontsize": 8.5,
        "figure.dpi": 300,
    })

    regime_df = pd.read_csv(rdir / "regime_summary.csv")
    regime_df = regime_df[regime_df["env_valid"] == "VALID"]

    # Fig 1: Crossover at F=1000 frames/tick across N=100..250,000 (+ Lookup_Only overlay on ingest)
    sub_f = regime_df[regime_df["frames_per_tick"] == 1000]
    fig, axes = plt.subplots(1, 3, figsize=(15.5, 4.4))
    workloads = [
        ("ingest_only",      "(a) Periodic CAN Ingestion (F = 1,000 / 10 ms)"),
        ("fusion_tick_only", "(b) Linear Sensor Fusion Sweep"),
        ("hybrid_cycle",     "(c) Hybrid Control Cycle (Ingest + Fusion)"),
    ]

    for ax, (wl, title) in zip(axes, workloads):
        wdf = sub_f[sub_f["workload"] == wl]
        if wl == "ingest_only":
            ldf = sub_f[sub_f["workload"] == "lookup_only"].sort_values("num_sensors")
            if not ldf.empty:
                ax.plot(
                    ldf["num_sensors"], ldf["median_p50_ns"] / 1000.0,
                    color="#7f7f7f", marker="x", linestyle=":", linewidth=1.4, markersize=4.0,
                    label="Shared Decode + SignalTable Lookup"
                )
        for pipe, st in STYLES.items():
            pdf = wdf[wdf["pipeline"] == pipe].sort_values("num_sensors")
            if pdf.empty:
                continue
            ax.plot(
                pdf["num_sensors"],
                pdf["median_p50_ns"] / 1000.0,
                color=st["color"], marker=st["marker"], linestyle=st["ls"],
                linewidth=1.7, markersize=4.5, label=st["label"]
            )
        ax.set_xscale("log")
        ax.set_yscale("log")
        ax.set_title(title)
        ax.set_xlabel("Tracked Channels (N)")
        ax.set_ylabel("Median Latency p50 (µs)")
        ax.grid(True, which="both", linestyle=":", alpha=0.5)

    axes[0].legend(loc="upper left", frameon=True)
    plt.tight_layout()
    plt.savefig(odir / "fig1_crossover_latency.png", dpi=300)
    plt.savefig(odir / "fig1_crossover_latency.pdf")
    plt.close(fig)

    # Fig 2: Unbatched Tail Latency (>=10,000 samples) at N=10,000 vs N=250,000 (F=1000, Dense)
    tail_df = pd.read_csv(rdir / "tail_summary.csv")
    tail_df = tail_df[(tail_df["env_valid"] == "VALID") & (tail_df["batched"] == 0)]
    fig2, (ax1, ax2) = plt.subplots(1, 2, figsize=(11.0, 4.2))
    pipes = ["OOP_Polymorphic", "OOP_Encapsulated", "ECS_EnTT", "Manual_SoA_HotCold"]
    labels = ["OOP\nPoly", "OOP\nEncap", "ECS\n(EnTT)", "Manual\nSoA"]

    for ax, n_val, title in [
        (ax1, 10000,  "(a) Fusion Tail Latency at N = 10,000 (F = 1,000, >=10k samples)"),
        (ax2, 250000, "(b) Fusion Tail Latency at N = 250,000 (F = 1,000, L3 Spill)"),
    ]:
        sub = tail_df[
            (tail_df["workload"] == "fusion_tick_only") &
            (tail_df["num_sensors"] == n_val) &
            (tail_df["frames_per_tick"] == 1000) &
            (tail_df["mapping_mode"] == "dense_id")
        ]
        p50s, p99s = [], []
        for p in pipes:
            row = sub[sub["pipeline"] == p]
            p50s.append(row["median_p50_ns"].values[0] / 1000.0 if not row.empty else 0.0)
            p99s.append(row["median_p99_ns"].values[0] / 1000.0 if not row.empty else 0.0)
        x = range(len(pipes))
        ax.bar([i - 0.18 for i in x], p50s, width=0.35, label="p50 Median (µs)", color="#4c78a8")
        ax.bar([i + 0.18 for i in x], p99s, width=0.35, label="p99 Tail (µs)", color="#e45756")
        ax.set_xticks(list(x))
        ax.set_xticklabels(labels)
        ax.set_ylabel("Latency (µs)")
        ax.set_title(title)
        ax.grid(True, axis="y", linestyle=":", alpha=0.5)

    ax1.legend(loc="upper left")
    plt.tight_layout()
    plt.savefig(odir / "fig2_tail_latency_jitter.png", dpi=300)
    plt.savefig(odir / "fig2_tail_latency_jitter.pdf")
    plt.close(fig2)
    print("Saved fig1_crossover_latency.{png,pdf} and fig2_tail_latency_jitter.{png,pdf}")


if __name__ == "__main__":
    main()
