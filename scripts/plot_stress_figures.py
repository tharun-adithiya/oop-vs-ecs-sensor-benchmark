#!/usr/bin/env python3
"""Regenerates separated churn (toggle & consume across density x churn rate) and branch-heavy figures from CSV only."""
import argparse
from pathlib import Path
import pandas as pd
import matplotlib.pyplot as plt


CHURN_STYLES = {
    "OOP_Polymorphic":      {"color": "#d62728", "marker": "s", "ls": "--", "label": "OOP Polymorphic (Flag)"},
    "OOP_Encapsulated":     {"color": "#ff7f0e", "marker": "^", "ls": "-",  "label": "OOP Encapsulated (Flag)"},
    "Manual_SoA_HotCold":   {"color": "#2ca02c", "marker": "D", "ls": "-.", "label": "Manual SoA hot/cold (Flag)"},
    "Manual_SoA_IndexList": {"color": "#17becf", "marker": "P", "ls": "-",  "label": "Manual SoA (Index List)"},
    "Manual_SoA_Bitset":    {"color": "#8c564b", "marker": "v", "ls": ":",  "label": "Manual SoA (Bitset)"},
    "ECS_EnTT":             {"color": "#1f77b4", "marker": "o", "ls": "-",  "label": "ECS (EnTT Tag)"},
    "ECS_EnTT_FlagOnly":    {"color": "#9467bd", "marker": "X", "ls": "--", "label": "ECS (EnTT Flag-Only)"},
    "ECS_EnTT_OwningGroup": {"color": "#e377c2", "marker": "*", "ls": "-.", "label": "ECS (EnTT Owning Group)"},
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
        "font.size": 9.5,
        "axes.titlesize": 10.5,
        "axes.labelsize": 9.5,
        "legend.fontsize": 7.5,
        "figure.dpi": 300,
    })

    churn_df = pd.read_csv(rdir / "churn_summary.csv")
    churn_df = churn_df[churn_df["env_valid"] == "VALID"]
    branch_df = pd.read_csv(rdir / "branch_summary.csv")
    branch_df = branch_df[branch_df["env_valid"] == "VALID"]

    # Fig 3: (a) Toggle @ N=250k, D=10%, (b) Consume @ N=250k, D=10%, (c) Branch-heavy across N
    fig, axes = plt.subplots(1, 3, figsize=(16.0, 4.5))

    for ax, wl, title in [
        (axes[0], "churn_toggle",  "(a) Churn Toggle Phase (N = 250k, Density = 10%)"),
        (axes[1], "churn_consume", "(b) Churn Consume Phase (N = 250k, Density = 10%)"),
    ]:
        sub = churn_df[
            (churn_df["workload"] == wl) &
            (churn_df["num_sensors"] == 250000) &
            (churn_df["density_pct"] == 10)
        ]
        for pipe, st in CHURN_STYLES.items():
            pdf = sub[sub["pipeline"] == pipe].sort_values("churn_pct")
            if pdf.empty:
                continue
            ax.plot(
                pdf["churn_pct"], pdf["median_p50_ns"] / 1000.0,
                color=st["color"], marker=st["marker"], linestyle=st["ls"],
                linewidth=1.5, markersize=4.5, label=st["label"]
            )
        ax.set_yscale("log")
        ax.set_title(title)
        ax.set_xlabel("Per-Tick Churn Rate (% of Active Alerted)")
        ax.set_ylabel("Median Latency p50 (µs, log)")
        ax.grid(True, which="both", linestyle=":", alpha=0.5)

    for pipe in ["OOP_Polymorphic", "OOP_Encapsulated", "Manual_SoA_HotCold", "ECS_EnTT"]:
        st = CHURN_STYLES[pipe]
        lbl = "Manual SoA hot/cold" if pipe == "Manual_SoA_HotCold" else st["label"]
        pdf = branch_df[branch_df["pipeline"] == pipe].sort_values("num_sensors")
        if pdf.empty:
            continue
        axes[2].plot(
            pdf["num_sensors"], pdf["median_p50_ns"] / 1000.0,
            color=st["color"], marker=st["marker"], linestyle=st["ls"],
            linewidth=1.7, markersize=4.8, label=lbl
        )
    axes[2].set_xscale("log")
    axes[2].set_yscale("log")
    axes[2].set_title("(c) Branch-Heavy Anomaly Filtering (F = 5,000)")
    axes[2].set_xlabel("Tracked Channels (N)")
    axes[2].set_ylabel("Median Latency p50 (µs, log)")
    axes[2].grid(True, which="both", linestyle=":", alpha=0.5)

    axes[0].legend(loc="upper left", ncol=1, frameon=True)
    plt.tight_layout()
    plt.savefig(odir / "fig3_stress_cases.png", dpi=300)
    plt.savefig(odir / "fig3_stress_cases.pdf")
    plt.close(fig)
    print("Saved fig3_stress_cases.{png,pdf}")


if __name__ == "__main__":
    main()
