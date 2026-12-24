#!/usr/bin/env python3
"""Generates 2D N x frames_per_tick speedup heatmap (Manual SoA and EnTT vs OOP Encapsulated) from CSV only."""
import argparse
from pathlib import Path
import numpy as np
import pandas as pd
import matplotlib.pyplot as plt
import seaborn as sns


def make_pivot(df, numerator_pipe, denom_pipe, workload):
    sub = df[(df["workload"] == workload) & (df["mapping_mode"] == "dense_id") & (df["traffic_mode"] == "periodic")]
    num = sub[sub["pipeline"] == numerator_pipe].pivot(index="num_sensors", columns="frames_per_tick", values="median_p50_ns")
    den = sub[sub["pipeline"] == denom_pipe].pivot(index="num_sensors", columns="frames_per_tick", values="median_p50_ns")
    # Speedup of denom over numerator: > 1.0 means numerator is faster than OOP_Encapsulated
    speedup = num / den
    return speedup.sort_index(ascending=False)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dir", default="results_hardened")
    ap.add_argument("--out-dir", default=".")
    args = ap.parse_args()

    rdir = Path(args.dir)
    odir = Path(args.out_dir)
    odir.mkdir(parents=True, exist_ok=True)

    df = pd.read_csv(rdir / "regime_summary.csv")
    df = df[df["env_valid"] == "VALID"]

    plt.rcParams.update({"font.size": 9.5, "figure.dpi": 300})
    fig, axes = plt.subplots(1, 2, figsize=(13.5, 5.2))

    specs = [
        (axes[0], "Manual_SoA_HotCold", "Manual SoA hot/cold vs. OOP Encapsulated (Hybrid Cycle)"),
        (axes[1], "ECS_EnTT",           "ECS (EnTT) vs. OOP Encapsulated (Hybrid Cycle)"),
    ]

    for ax, pipe, title in specs:
        piv = make_pivot(df, "OOP_Encapsulated", pipe, "hybrid_cycle")
        sns.heatmap(
            piv, annot=True, fmt=".2f", cmap="RdYlGn", center=1.0, vmin=0.35, vmax=2.6,
            cbar_kws={"label": "Speedup (>1.0 = faster than OOP Encap)"},
            ax=ax
        )
        ax.set_title(title)
        ax.set_xlabel("Frames per 10 ms Tick (F)")
        ax.set_ylabel("Tracked Channels (N)")

    plt.tight_layout()
    plt.savefig(odir / "fig5_regime_map_heatmap.png", dpi=300)
    plt.savefig(odir / "fig5_regime_map_heatmap.pdf")
    plt.close(fig)
    print("Saved fig5_regime_map_heatmap.{png,pdf}")


if __name__ == "__main__":
    main()
