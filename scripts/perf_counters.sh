#!/usr/bin/env bash
set -euo pipefail

BIN="${1:-build/sensor_bench}"
OUT_DIR="${2:-results_hardened}"
CORE="${CORE:-3}"
SIBLING="${SIBLING:-9}"
FORCE_ENV="${FORCE_ENV:-0}"

mkdir -p "$OUT_DIR"

GOV=$(cat "/sys/devices/system/cpu/cpu${CORE}/cpufreq/scaling_governor" 2>/dev/null || echo unknown)
PARANOID=$(cat /proc/sys/kernel/perf_event_paranoid 2>/dev/null || echo unknown)
SIB_BUSY=$(mpstat -P "${CORE},${SIBLING}" 1 1 2>/dev/null | awk -v s="$SIBLING" '$2==s {printf "%.2f", 100.0-$NF; exit}')
SIB_BUSY="${SIB_BUSY:-100.00}"

ENV_VALID="VALID"
if [[ "$GOV" != "performance" ]] || [[ "$PARANOID" -gt 1 ]] || awk -v b="$SIB_BUSY" 'BEGIN{exit !(b > 5.0)}'; then
  ENV_VALID="INVALID"
  if [[ "$FORCE_ENV" != "1" ]]; then
    echo "[ENV_GUARD] Refusing perf_counters.sh: governor=${GOV}, paranoid=${PARANOID}, cpu${SIBLING}_busy=${SIB_BUSY}%" >&2
    echo "Set FORCE_ENV=1 to run anyway (results marked INVALID)." >&2
    exit 2
  fi
fi

# Exact Zen 3 PMU events (see docs/METHODOLOGY.md for `perf list --details` quotes)
EVENTS="cycles,instructions,L1-dcache-load-misses,l2_cache_req_stat.ls_rd_blk_c,ls_dmnd_fills_from_sys.mem_io_local,dTLB-load-misses,branches,branch-misses"

RAW_LOG="${OUT_DIR}/perf_counters_raw.txt"
CSV_OUT="${OUT_DIR}/perf_counters.csv"
: > "$RAW_LOG"
echo "env_valid,pipeline,workload,num_sensors,frames_per_tick,samples,p50_ns,cycles,instructions,ipc,insn_per_op,l1d_load_misses,l2_demand_dc_misses,l3_miss_dram_fills,dtlb_load_misses,branches,branch_misses,branch_miss_pct" > "$CSV_OUT"

run_one() {
  local pipe="$1"
  local wl="$2"
  local n="$3"
  local f="$4"
  local samp="$5"

  echo ">>> $pipe $wl N=$n F=$f samples=$samp" | tee -a "$RAW_LOG"
  local tmp_stat="/tmp/perf_stat_one.txt"
  local tmp_bench="/tmp/perf_bench_one.csv"

  taskset -c "$CORE" perf stat -x, -e "$EVENTS" -o "$tmp_stat" -- \
    "$BIN" --single "$pipe" "$wl" "$n" "$f" --samples "$samp" > "$tmp_bench" 2>> "$RAW_LOG" || true

  cat "$tmp_stat" >> "$RAW_LOG"

  local p50
  p50=$(grep -v "^run_id" "$tmp_bench" | grep -v "Lookup_Only" | tail -n 1 | cut -d, -f19)
  p50="${p50:-0}"

  ~/bench-venv/bin/python - "$tmp_stat" "$ENV_VALID" "$pipe" "$wl" "$n" "$f" "$samp" "$p50" >> "$CSV_OUT" <<'PY'
import sys
stat_path, env_valid, pipe, wl, n, f, samp, p50 = sys.argv[1:]
n_i, f_i, samp_i = int(n), int(f), int(samp)
vals = {}
with open(stat_path) as fp:
    for line in fp:
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        parts = line.split(",")
        if len(parts) < 3:
            continue
        try:
            v = float(parts[0])
        except ValueError:
            v = 0.0
        ev = parts[2].split(":")[0]
        vals[ev] = v

cyc = vals.get("cycles", 0.0)
ins = vals.get("instructions", 0.0)
l1m = vals.get("L1-dcache-load-misses", 0.0)
l2m = vals.get("l2_cache_req_stat.ls_rd_blk_c", 0.0)
drm = vals.get("ls_dmnd_fills_from_sys.mem_io_local", 0.0)
tlb = vals.get("dTLB-load-misses", 0.0)
br  = vals.get("branches", 0.0)
brm = vals.get("branch-misses", 0.0)

ipc = (ins / cyc) if cyc > 0 else 0.0
# Normalize instructions per frame (ingest) or per channel (fusion/branch)
# Note: includes warmup/priming overhead (~10-15%) at small sample counts; high-sample counts isolate steady loop.
ops = (samp_i * f_i) if wl == "ingest" else (samp_i * n_i)
insn_per_op = (ins / ops) if ops > 0 else 0.0
brm_pct = (brm / br * 100.0) if br > 0 else 0.0

print(f"{env_valid},{pipe},{wl},{n_i},{f_i},{samp_i},{p50},{int(cyc)},{int(ins)},{ipc:.3f},{insn_per_op:.2f},{int(l1m)},{int(l2m)},{int(drm)},{int(tlb)},{int(br)},{int(brm)},{brm_pct:.3f}")
PY
  rm -f "$tmp_stat" "$tmp_bench"
}

PIPELINES=(OOP_Polymorphic OOP_Encapsulated Manual_SoA_HotCold ECS_EnTT)

# 1. Ingest PMU breakdown (N=1000, 25000, 250000 at F=5000; plus EnTT ablation at N=250000)
for n in 1000 25000 250000; do
  for p in "${PIPELINES[@]}"; do
    run_one "$p" ingest "$n" 5000 2000
  done
done
run_one ECS_EnTT_ViewGet ingest 250000 5000 2000
run_one ECS_EnTT_RegistryGet ingest 250000 5000 2000

# 2. Fusion PMU breakdown (L3-resident N=250000 vs DRAM-spilling appendix N=2000000)
for p in "${PIPELINES[@]}"; do
  run_one "$p" fusion 250000 5000 1000
done
for p in OOP_Encapsulated Manual_SoA_HotCold ECS_EnTT; do
  run_one "$p" fusion 2000000 5000 200
done

# 3. Branch-heavy PMU & branch-miss rate across N=1k, 10k, 50k, 250k (plus N=2M appendix)
for n in 1000 10000 50000 250000; do
  for p in "${PIPELINES[@]}"; do
    run_one "$p" branch "$n" 5000 1000
  done
done
for p in OOP_Encapsulated Manual_SoA_HotCold ECS_EnTT; do
  run_one "$p" branch 2000000 5000 200
done

echo "Saved $CSV_OUT and $RAW_LOG"
