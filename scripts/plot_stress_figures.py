import pandas as pd
import matplotlib.pyplot as plt

df = pd.read_csv("results_stress.csv")

plt.rcParams.update({
    "font.size": 10,
    "axes.titlesize": 11,
    "axes.labelsize": 10,
    "legend.fontsize": 8.5,
    "figure.dpi": 300
})

styles = {
    "OOP_Polymorphic":  {"color": "#d62728", "marker": "s", "ls": "--", "label": "OOP Polymorphic (unique_ptr)"},
    "OOP_Encapsulated": {"color": "#ff7f0e", "marker": "^", "ls": "-",  "label": "OOP Encapsulated (AoS)"},
    "OOP_HotColdSplit": {"color": "#2ca02c", "marker": "D", "ls": "-.", "label": "Manual Hot/Cold Split"},
    "ECS_EnTT":         {"color": "#1f77b4", "marker": "o", "ls": "-",  "label": "ECS (EnTT)"},
}

fig, axes = plt.subplots(1, 3, figsize=(15, 4.3))

# Panel (a) & (b): Component Churn at N=25,000 and N=250,000
for ax, n_val, title in [
    (axes[0], 25000,  "(a) Component Churn Penalty (N = 25,000)"),
    (axes[1], 250000, "(b) Component Churn Penalty (N = 250,000)")
]:
    sub = df[(df["workload"] == "component_churn") & (df["num_sensors"] == n_val)]
    for pipe, st in styles.items():
        p_df = sub[sub["pipeline"] == pipe].sort_values("param_val")
        ax.plot(
            p_df["param_val"],
            p_df["p50_total_ns"] / 1000.0,
            color=st["color"],
            marker=st["marker"],
            linestyle=st["ls"],
            linewidth=1.7,
            markersize=5,
            label=st["label"]
        )
    ax.set_title(title)
    ax.set_xlabel("Per-Tick Component Churn Rate (%)")
    ax.set_ylabel("Median Latency p50 (µs)")
    ax.grid(True, linestyle=":", alpha=0.5)

# Panel (c): Branch-Heavy Anomaly Filtering across Sensor Counts
sub_b = df[df["workload"] == "branch_heavy"]
for pipe, st in styles.items():
    p_df = sub_b[sub_b["pipeline"] == pipe].sort_values("num_sensors")
    axes[2].plot(
        p_df["num_sensors"],
        p_df["p50_total_ns"] / 1000.0,
        color=st["color"],
        marker=st["marker"],
        linestyle=st["ls"],
        linewidth=1.7,
        markersize=5,
        label=st["label"]
    )
axes[2].set_xscale("log")
axes[2].set_yscale("log")
axes[2].set_title("(c) Branch-Heavy Anomaly Filtering")
axes[2].set_xlabel("Tracked Sensor Count (N)")
axes[2].set_ylabel("Median Latency p50 (µs)")
axes[2].grid(True, which="both", linestyle=":", alpha=0.5)

axes[0].legend(loc="upper left", frameon=True)
plt.tight_layout()
plt.savefig("fig3_stress_cases.png", dpi=300)
plt.savefig("fig3_stress_cases.pdf")
print("Saved fig3_stress_cases.{png,pdf}")
