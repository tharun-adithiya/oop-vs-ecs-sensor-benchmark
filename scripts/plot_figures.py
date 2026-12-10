import pandas as pd
import matplotlib.pyplot as plt

df = pd.read_csv("results_crossover.csv")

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
workloads = [
    ("ingest_only",      "(a) Random CAN Ingestion (20k frames)"),
    ("fusion_tick_only", "(b) Linear Sensor Fusion Sweep"),
    ("hybrid_cycle",     "(c) Hybrid Control Cycle (Ingest + Fusion)")
]

for ax, (wl, title) in zip(axes, workloads):
    sub = df[df["workload"] == wl]
    for pipe, st in styles.items():
        p_df = sub[sub["pipeline"] == pipe].sort_values("num_sensors")
        ax.plot(
            p_df["num_sensors"],
            p_df["p50_total_ns"] / 1000.0,  # convert ns -> us
            color=st["color"],
            marker=st["marker"],
            linestyle=st["ls"],
            linewidth=1.7,
            markersize=4.5,
            label=st["label"]
        )
    ax.set_xscale("log")
    ax.set_yscale("log")
    ax.set_title(title)
    ax.set_xlabel("Tracked Sensor Count (N)")
    ax.set_ylabel("Median Latency p50 (µs)")
    ax.grid(True, which="both", linestyle=":", alpha=0.5)

axes[0].legend(loc="upper left", frameon=True)
plt.tight_layout()
plt.savefig("fig1_crossover_latency.png", dpi=300)
plt.savefig("fig1_crossover_latency.pdf")

# Figure 2: Tail Latency (p99) and Jitter at N=10,000 vs N=250,000 on Fusion Tick
fig2, (ax1, ax2) = plt.subplots(1, 2, figsize=(10.5, 4.0))
for ax, n_val, title in [
    (ax1, 10000,  "(a) Fusion Tail Latency & Jitter at N = 10,000"),
    (ax2, 250000, "(b) Fusion Tail Latency & Jitter at N = 250,000 (L3 Spill)")
]:
    sub = df[(df["workload"] == "fusion_tick_only") & (df["num_sensors"] == n_val)]
    pipes = ["OOP_Polymorphic", "OOP_Encapsulated", "ECS_EnTT", "OOP_HotColdSplit"]
    p50s = [sub[sub["pipeline"] == p]["p50_total_ns"].values[0] / 1000.0 for p in pipes]
    p99s = [sub[sub["pipeline"] == p]["p99_total_ns"].values[0] / 1000.0 for p in pipes]

    x = range(len(pipes))
    ax.bar([i - 0.18 for i in x], p50s, width=0.35, label="p50 Median (µs)", color="#4c78a8")
    ax.bar([i + 0.18 for i in x], p99s, width=0.35, label="p99 Tail (µs)", color="#e45756")
    ax.set_xticks(list(x))
    ax.set_xticklabels(["OOP\nPoly", "OOP\nEncap", "ECS\n(EnTT)", "Manual\nSplit"])
    ax.set_ylabel("Latency (µs)")
    ax.set_title(title)
    ax.grid(True, axis="y", linestyle=":", alpha=0.5)

ax1.legend(loc="upper right")
plt.tight_layout()
plt.savefig("fig2_tail_latency_jitter.png", dpi=300)
plt.savefig("fig2_tail_latency_jitter.pdf")
print("Saved fig1_crossover_latency.{png,pdf} and fig2_tail_latency_jitter.{png,pdf}")
