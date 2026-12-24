#!/usr/bin/env python3
"""Regenerates separated churn (headlining D<=5%, C<=5%; appendix D=1..50%) and branch-heavy figures from CSV only."""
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


def plot_churn_pair(df, n_val, density, out_png, out_pdf, branch_df=None):
    ncols = 3 if branch_df is not None else 2
    fig, axes = plt.subplots(1, ncols, figsize=(5.4 * ncols, 4.5))

    for ax, wl, title in [
        (axes[0], "churn_toggle",  f"(a) Churn Toggle (N = {n_val//1000}k, D = {density}%)"),
        (axes[1], "churn_consume", f"(b) Churn Consume (N = {n_val//1000}k, D = {density}%)"),
    ]:
        sub = df[
            (df["workload"] == wl) &
            (df["num_sensors"] == n_val) &
            (df["density_pct"] == density)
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

    if branch_df is not None:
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
    plt.savefig(out_png, dpi=300)
    plt.savefig(out_pdf)
    plt.close(fig)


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

    churn_low_df = pd.read_csv(rdir / "churn_low_summary.csv")
    churn_low_df = churn_low_df[churn_low_df["env_valid"] == "VALID"]
    branch_df = pd.read_csv(rdir / "branch_summary.csv")
    branch_df = branch_df[branch_df["env_valid"] == "VALID"]

    # Headline Fig 3: realistic low-density/low-churn regime (D=5%, C<=5%) + Branch-heavy
    plot_churn_pair(
        churn_low_df, 250000, 5,
        odir / "fig3_stress_cases.png", odir / "fig3_stress_cases.pdf",
        branch_df=branch_df
    )

    # Appendix Fig 3b: extreme stress churn regime (D=10%, C=1..50%)
    churn_ext_path = rdir / "churn_summary.csv"
    if churn_ext_path.exists():
        churn_ext_df = pd.read_csv(churn_ext_path)
        churn_ext_df = churn_ext_df[churn_ext_df["env_valid"] == "VALID"]
        plot_churn_pair(
            churn_ext_df, 250000, 10,
            odir / "fig3b_churn_extreme_appendix.png", odir / "fig3b_churn_extreme_appendix.pdf",
            branch_df=None
        )
    print("Saved fig3_stress_cases.{png,pdf} and fig3b_churn_extreme_appendix.{png,pdf}")


if __name__ == "__main__":
    main()
