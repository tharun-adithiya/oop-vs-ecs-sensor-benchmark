# Phase 1 Findings: Hardened vs. Original Micro-Benchmark

All measurements below are backed by CSVs in `results_hardened/` (`env_valid=VALID`, `governor=performance`, `boost=1`, `SMT=1`, `THP=always [madvise] never`, `perf_event_paranoid=1`, pinned to logical CPU 3 via `taskset -c 3` with SMT sibling CPU 9 verified at `0.00%` busy via `mpstat -P 3,9`). Zero `--quick` results appear in this document.

---

## 1. Verdict on Original Conclusions

| Original Claim | Status | Hardened Finding & Supporting CSV |
|---|---|---|
| **Manual hot/cold SoA (`Manual_SoA_HotCold`) is fastest throughout** | **Survived (strengthened)** | Wins **50/50** `(N, F)` cells in `regime_summary.csv` (`1.06×–5.94×` faster than `OOP_Encapsulated` on `hybrid_cycle`), wins all `headroom_summary.csv` cells, and achieves `5.039` IPC / `0.500` L1d misses/visit in `pmu_roi.csv`. |
| **Fusion sweeps converge below `~1e3` channels** | **Survived** | At `N <= 1,000`, `fusion_tick_only` is `< 1.5 µs` (`< 0.015%` of 10 ms budget) across all four layouts (`regime_summary.csv`, `tail_summary.csv`). |
| **Random-ID ingestion is `~2×` slower in EnTT even at `N=10`** | **Survived (proven architectural, not codegen)** | `pmu_roi.csv` (`N=250k, F=5000`) shows `ECS_EnTT` (`187.02 µs`, `1.87%` budget) is `2.25×` slower than `Manual_SoA_HotCold` (`83.17 µs`, `0.83%`) due to `1.22×` instructions/frame (`77.18` vs `63.18`) and `0.54×` IPC (`0.439` vs `0.813`); `6.384` L1d / `5.646` L2 misses/frame vs `3.907` / `3.358`. |
| **EnTT beats OOP in `hybrid_cycle` only around `N = 100k–250k`** | **Changed (artifact of `F=20,000`)** | `bridge_summary.csv` confirms that at `F=20,000`, `ECS_EnTT` only flips `OOP_Encapsulated` at `N=250k` (`1,062.16 µs` vs `2,295.07 µs`). However, at realistic single-bus `F=50–250` (`regime_summary.csv`), crossover drops 20–50× earlier to **`N = 5,000`** (`1.26×` at `F=50`, `1.14×` at `F=250`), and at `F=1,000` to **`N = 50,000`** (`1.17×`). |
| **ECS degrades much faster than OOP under component churn** | **Changed (needs toggle vs consume split)** | In realistic low-churn (`D<=5%, C<=5%`, `churn_low_summary.csv`), tag-churn `ECS_EnTT` toggle (`50.71 µs` at `N=250k, D=5%, C=5%`) is `13.5×` slower than `Manual_SoA_HotCold` (`3.75 µs`), **but** `ECS_EnTT_OwningGroup` consume (`6.24 µs`) and `Manual_SoA_IndexList` (`11.12 µs`) beat full-scan `Manual_SoA_HotCold` (`289.79 µs`) by `26×–46×`. |
| **"Layouts converge while cache-resident" in `branch_heavy`** | **Changed (partially retired)** | Layouts do **not** converge at L3-resident `N=10k–100k`: `Manual_SoA_HotCold` and `ECS_EnTT_RawPages` lead `OOP_Encapsulated` by `1.18×–1.20×` (`71.5 / 71.1 vs 85.6 µs` at `10k`; `606.4 / 608.7 vs 723.9 µs` at `100k`, `branch_summary.csv`), expanding to `1.76×–1.77×` at `N=250k` (`1,415.6 / 1,428.4 µs` vs `2,508.4 µs`) and `3.60×–4.55×` at `N=2M` (`10.91 / 8.65 ms` vs `39.34 ms`, and `4.64×` on warm `pmu_roi.csv` `250k` fusion / `4.75×` on `2M` `branch` `RawPages`). |
| **3.8× `OOP_Encapsulated` fusion `p99/p50` tail-latency ratio** | **Retired (not reproduced)** | With `>= 10,000` unbatched samples (`tail_summary.csv`), `OOP_Encapsulated` fusion `p99/p50` is `1.30×` at `N=10k` and `1.40×` at `N=250k` (`Manual_SoA_HotCold`: `1.47×` at `10k`, `1.15×` at `250k`; `ECS_EnTT`: `1.32×` at `10k`, `1.09×` at `250k`). |

---

## 2. Bridging Old (`F=20,000`) vs. New (`N × F` Regime)

Running the hardened harness (`SignalTable` + periodic traffic + universal priming) at `F = 20,000` (`results_hardened/bridge_summary.csv`, `10` launches) separates the **harness changes** from the **frames-per-tick axis** (`hybrid_cycle`, `p50` µs, `%` of 10 ms tick budget):

| `N` | `F` | Traffic / Harness | `OOP_Polymorphic` | `OOP_Encapsulated` | `Manual_SoA_HotCold` | `ECS_EnTT` | `ECS` vs `OOP_Encap` |
|---:|---:|---|---:|---:|---:|---:|---:|
| `10,000` | `20,000` | Old Baseline (uniform `% N`) | `93.06` (`0.93%`) | `72.77` (`0.73%`) | `51.07` (`0.51%`) | `132.71` (`1.33%`) | `0.55×` |
| `10,000` | `20,000` | Hardened Bridge (`SignalTable`) | `290.57` (`2.91%`) | `222.11` (`2.22%`) | `201.42` (`2.01%`) | `357.58` (`3.58%`) | `0.62×` |
| `100,000` | `20,000` | Old Baseline | `355.90` (`3.56%`) | `282.40` (`2.82%`) | `194.64` (`1.95%`) | `416.50` (`4.17%`) | `0.68×` |
| `100,000` | `20,000` | Hardened Bridge | `696.09` (`6.96%`) | `546.84` (`5.47%`) | `340.67` (`3.41%`) | `726.99` (`7.27%`) | `0.75×` |
| `250,000` | `20,000` | Old Baseline | `1,004.90` (`10.05%`) | `945.83` (`9.46%`) | `269.01` (`2.69%`) | `592.47` (`5.92%`) | `1.60×` |
| `250,000` | `20,000` | Hardened Bridge | `2,644.83` (`26.45%`) | `2,295.07` (`22.95%`) | `535.89` (`5.36%`) | `1,062.16` (`10.62%`) | **`2.16×`** |
| `5,000` | `50` | Hardened Regime (`regime_summary.csv`) | `10.17` (`0.10%`) | `9.63` (`0.10%`) | `4.46` (`0.04%`) | `7.64` (`0.08%`) | **`1.26×`** |
| `50,000` | `1,000` | Hardened Regime (`regime_summary.csv`) | `127.13` (`1.27%`) | `101.71` (`1.02%`) | `47.05` (`0.47%`) | `87.23` (`0.87%`) | **`1.17×`** |

**Takeaway:** With `F=20,000` held constant, adding `SignalTable` + periodic traffic increases ingest work identically across layouts (`bridge_summary.csv`), so `ECS_EnTT` still does not beat `OOP_Encapsulated` until `N=250,000` (`2.16×`). Reducing `F` from `20,000` to realistic single-bus/gateway rates (`50–1,000`) is what shifts the `ECS_EnTT` crossover down to `N = 5,000–50,000`.

### Lookup-Subtraction Estimates (`ingest_only`, `regime_summary.csv`, `F = 1,000`)
Subtracting `Lookup_Only` from `ingest_total` provides an **estimate** of layout-attributable ingest cost (overlapping out-of-order execution on Zen 3 means decode/hash latency partially hides behind memory stalls):
- At `N=10,000, F=1,000`: `Lookup_Only = 4.16 µs`; estimated layout delta: `Manual_SoA_HotCold +4.90 µs` (`9.06 µs` total), `OOP_Encapsulated +5.57 µs` (`9.73 µs`), `OOP_Polymorphic +9.01 µs` (`13.17 µs`), `ECS_EnTT +12.33 µs` (`16.49 µs`).
- At `N=250,000, F=1,000`: `Lookup_Only = 7.05 µs`; estimated layout delta: `Manual_SoA_HotCold +9.80 µs` (`16.85 µs`), `OOP_Encapsulated +11.77 µs` (`18.82 µs`), `OOP_Polymorphic +20.97 µs` (`28.02 µs`), `ECS_EnTT +29.09 µs` (`36.14 µs`).

### Hybrid Superadditivity Breakdown (`N = 250,000, F = 20,000`, `hybrid_breakdown_summary.csv` & `pmu_roi.csv`)

In the original and bridge `F=20,000` configuration (`N=250,000`), `OOP_Encapsulated` `hybrid_cycle` (`2,295.1 µs` in `bridge_summary.csv`; `2,568.3 µs` unsplit / `2,569.6 µs` split in `hybrid_breakdown_summary.csv`) substantially exceeds the sum of its standalone `ingest_only` (`583.0 µs`) and `fusion_tick_only` (`1,029.8 µs`) stages (`1,612.8 µs`, a **`+956.8 µs` / `+59%` superadditive penalty**), whereas `Manual_SoA_HotCold` and `ECS_EnTT` remain nearly additive (`10` launches, `1,000` samples/launch, `steady_clock` timed per stage inside the hybrid loop):

| Pipeline | Standalone Ingest (µs / % tick) | Standalone Fusion (µs / % tick) | Sum (`in + fu`) | Hybrid Ingest Stage (µs) | Hybrid Fusion Stage (µs) | Hybrid Split Total (µs) | Unsplit `ingest+fusion` (µs) | Hybrid `L2` / `DRAM` fills per tick (`pmu_roi.csv`) |
|---|---:|---:|---:|---:|---:|---:|---:|---|
| `Manual_SoA_HotCold` | `364.3` (`3.64%`) | `177.2` (`1.77%`) | `541.5` | `378.4` (`+3.9%`) | `176.4` (`-0.5%`) | `556.6` (`5.57%`) | `558.4` (`5.58%`) | `78.5k` / **`1.18k`** (`IPC 1.802`) |
| `ECS_EnTT` | `769.4` (`7.69%`) | `295.8` (`2.96%`) | `1,065.2` | `807.0` (`+4.9%`) | `298.5` (`+0.9%`) | `1,105.5` (`11.06%`) | `1,131.1` (`11.31%`) | `112.1k` / **`1.96k`** (`IPC 1.315`) |
| `OOP_Encapsulated` | `583.0` (`5.83%`) | `1,029.8` (`10.30%`) | `1,612.8` | **`1,329.4` (`2.28×`)** | **`1,234.7` (`1.20×`)** | **`2,569.6`** (`25.70%`) | **`2,568.3`** (`25.68%`) | `253.6k` / **`49.82k`** (`IPC 0.454`) |
| `OOP_Polymorphic` | `733.7` (`7.34%`) | `1,212.8` (`12.13%`) | `1,946.5` | `1,066.0` (`1.45×`) | `824.2` *(re-alloc)* | `1,912.4` (`19.12%`) | `3,034.9` (`30.35%`) | `188.8k` / `23.99k` (`IPC 0.664`) |

Per-launch medians (`hybrid_breakdown_all_launches.csv`, runs `1..10`, `µs`):
- **`OOP_Encapsulated`:** standalone ingest `550.4–610.6`, standalone fusion `955.6–1,127.2`, **`hybrid_ingest` `1,279.2–1,387.4`**, **`hybrid_fusion` `1,198.5–1,303.9`**, **`hybrid_total` `2,481.7–2,704.7`** (every launch matches unsplit `ingest+fusion` `2,485.3–2,624.6`).
- **`ECS_EnTT`:** standalone ingest `755.2–779.4`, standalone fusion `294.5–296.6`, **`hybrid_ingest` `755.8–835.2`**, **`hybrid_fusion` `295.6–301.2`**, **`hybrid_total` `1,057.8–1,138.0`** (unsplit `1,076.7–1,173.4` + one launch at `1,478.2`).

**Mechanism:** In `OOP_Encapsulated`, `250,000 × 272 B = 68.0 MB` (`2.1×` the 32 MiB L3). When `run_fusion_tick` linearly sweeps all `68.0 MB`, it evicts every `SensorObject` cache line from L3. The next tick's `process_batch(20,000)` suffers cold DRAM/L2 misses on random target updates (`hybrid_ingest` jumps `2.28×`, from `583.0 µs` to `1,329.4 µs`), while dirty modified cache lines from `ingest` increase pressure during the subsequent `fusion` sweep (`1,029.8 -> 1,234.7 µs`). Overall ROI `pmu_roi.csv` shows `OOP_Encapsulated` suffers **`49,817` DRAM fills/tick** (`42.3×` more than `Manual_SoA_HotCold`'s `1,178` and `25.4×` more than `ECS_EnTT`'s `1,965`), because `Manual_SoA_HotCold` (`8.0 MB` hot array) and `ECS_EnTT` (`8.0 MB` packed `HotSensorRecord` pool + `~2 MB` sparse pages) keep all hot data L3-resident across both stages. *(Note on `OOP_Polymorphic`: unsplit `ingest+fusion` ran on the fragmented instance from `ingest`/`fusion` (`3,004–3,148 µs` in 6/10 launches, `1,958–2,081 µs` in 4/10), whereas constructing a second pipeline instance for the split-timed loop allocated freshly coalesced chunks and stayed at `1,815–2,139 µs` across all 10 launches; in split timing on `OOP_Encapsulated` and `OOP_Polymorphic`, minor `nivcsw` flagged the split loop in 6–10 launches solely due to longer combined stage duration.)*

---

## 3. Capacity Headroom (`p99 <= --headroom-pct`% of 10 ms Tick Budget; Default `10% = 1,000 µs`)

Bracket-and-bisect search (`5,000`-channel resolution for `<= 300k`, `25,000` above `300k`; threshold configurable via `--headroom-pct`) confirmed with `10` launches × `10,000` unbatched samples per boundary point (`results_hardened/headroom_all_launches.csv` & `results_hardened/headroom_summary.csv`, `hybrid_cycle`):

| `F` | Pipeline | Median Max Valid `N` (`[min–max]` across 10 launches) | `p50` at `lo_N` (µs / % budget) | `p99` at `lo_N` (µs / % budget) | Median Failing `hi_N` & `p99` (µs / % budget) |
|---:|---|---:|---:|---:|---|
| `100` | `OOP_Polymorphic` | `195,000` (`[170k–250k]`) | `468.6` (`4.69%`) | `695.7` (`6.96%`) | `200,000`: `p99 = 643.1 µs` *(bimodal flip)* |
| `100` | `OOP_Encapsulated` | `205,000` (`[180k–220k]`) | `532.6` (`5.33%`) | `955.7` (`9.56%`) | `210,000`: `p99 = 1,032.9 µs` (`10.33%`) |
| `100` | `ECS_EnTT` | `637,500` (`[475k–675k]`) | `785.3` (`7.85%`) | `959.9` (`9.60%`) | `662,500`: `p99 = 1,015.9 µs` (`10.16%`) |
| `100` | `ECS_EnTT_RawPages` | `712,500` (`[575k–825k]`) | `644.5` (`6.45%`) | `949.1` (`9.49%`) | `737,500`: `p99 = 1,011.1 µs` (`10.11%`) |
| `100` | `Manual_SoA_HotCold` | **`750,000`** (`[575k–800k]`) | `668.8` (`6.69%`) | `940.0` (`9.40%`) | `775,000`: `p99 = 1,021.7 µs` (`10.22%`) |
| `1,000` | `OOP_Polymorphic` | `190,000` (`[145k–235k]`) | `571.0` (`5.71%`) | `938.0` (`9.38%`) | `195,000`: `p99 = 667.6 µs` *(bimodal flip)* |
| `1,000` | `OOP_Encapsulated` | `195,000` (`[165k–205k]`) | `558.7` (`5.59%`) | `970.0` (`9.70%`) | `200,000`: `p99 = 1,023.6 µs` (`10.24%`) |
| `1,000` | `ECS_EnTT` | `550,000` (`[450k–625k]`) | `770.9` (`7.71%`) | `950.1` (`9.50%`) | `575,000`: `p99 = 1,012.4 µs` (`10.12%`) |
| `1,000` | `ECS_EnTT_RawPages` | `637,500` (`[575k–725k]`) | `656.0` (`6.56%`) | `947.7` (`9.48%`) | `662,500`: `p99 = 1,019.3 µs` (`10.19%`) |
| `1,000` | `Manual_SoA_HotCold` | **`700,000`** (`[600k–775k]`) | `636.3` (`6.36%`) | `934.5` (`9.35%`) | `725,000`: `p99 = 1,017.4 µs` (`10.17%`) |
| `5,000` | `OOP_Polymorphic` | `157,500` (`[135k–210k]`) | `537.8` (`5.38%`) | `782.4` (`7.82%`) | `162,500`: `p99 = 1,057.5 µs` (`10.58%`) |
| `5,000` | `OOP_Encapsulated` | `167,500` (`[135k–185k]`) | `559.8` (`5.60%`) | `985.6` (`9.86%`) | `172,500`: `p99 = 1,032.7 µs` (`10.33%`) |
| `5,000` | `ECS_EnTT` | `325,000` (`[235k–400k]`) | `681.7` (`6.82%`) | `890.9` (`8.91%`) | `350,000`: `p99 = 996.8 µs` (`9.97%`) |
| `5,000` | `ECS_EnTT_RawPages` | `400,000` (`[350k–475k]`) | `691.8` (`6.92%`) | `931.0` (`9.31%`) | `425,000`: `p99 = 1,029.7 µs` (`10.30%`) |
| `5,000` | `Manual_SoA_HotCold` | **`550,000`** (`[475k–625k]`) | `739.3` (`7.39%`) | `967.0` (`9.67%`) | `575,000`: `p99 = 1,020.1 µs` (`10.20%`) |

- **Key scaling insight:** Contiguous `OOP_Encapsulated` (`272 B/ch`) hits the `1,000 µs` (`10%`) p99 wall right around **`N = 167.5k–205k`** (`45.6–55.8 MB`, overflowing the 32 MiB Zen 3 L3 cache). Splitting hot fields into `32 B` dense arrays extends capacity headroom by **`2.0×–3.3×`** for `ECS_EnTT` (`325k–637.5k`), **`2.4×–3.6×`** for page-wise `ECS_EnTT_RawPages` (`400k–712.5k`), and **`3.3×–3.7×`** for `Manual_SoA_HotCold` (`550k–750k`). On `OOP_Polymorphic`, re-allocation at each bisection step occasionally lands on a freshly coalesced glibc arena, making `hi_N` faster than `lo_N` in launches where `lo_N` had fragmented allocation and `hi_N` coalesced (`F=100` / `F=1,000`).

---

## 4. `OOP_Polymorphic` `N=250k` Fusion Bimodality, Heap-State Factor & Why Fast Mode Beats `OOP_Encapsulated`

In `results_hardened/tail_all_launches.csv` (`N=250k, F=1,000, fusion_tick_only`), per-launch medians (µs) are:
- **`Manual_SoA_HotCold`**: `167.2, 170.6, 168.4, 179.2, 177.0, 170.9, 170.7, 179.7, 169.7, 182.0` (unimodal, `167–182 µs`)
- **`ECS_EnTT`**: `284.8, 287.6, 285.3, 286.1, 289.8, 287.8, 288.2, 289.0, 287.8, 298.7` (unimodal, `285–299 µs`)
- **`OOP_Encapsulated`**: `893.9, 909.2, 920.7, 921.9, 889.8, 974.8, 946.7, 1013.4, 956.3, 944.5` (unimodal, `890–1,013 µs`, median `933.2 µs`)
- **`OOP_Polymorphic`**: **`566.5, 581.9, 584.2, 593.7`** (4 fast launches, fast-mode median **`583.1 µs`**) vs **`995.2, 1062.0, 1099.0, 1166.4, 1202.7, 1206.9`** (6 slow launches, slow-mode median **`1,132.7 µs`**; **slow/fast ratio `1.94×`**). The same split appears in `hybrid_breakdown_all_launches.csv` (`N=250k, F=20k`, standalone fusion): `4/10` fast (`616.9–657.8 µs`, median **`640.3 µs`**) vs `6/10` slow (`1,208.2–1,295.2 µs`, median **`1,253.2 µs`**; **slow/fast `1.96×`**).

**Why fast-mode `OOP_Polymorphic` (`583–612 µs`) beats `OOP_Encapsulated` (`933–1,346 µs`):**
1. Disassembly (`objdump -dC`) confirms GCC devirtualizes `ConcreteCanSensorNode::on_fusion_tick` (`final`), so there is no indirect call penalty (`17.00` vs `16.00` insns/elem from dereferencing `nodes_[i]`).
2. `OopPolymorphicPipeline::init_with_table` allocates `0x118 = 280 B` nodes (`8 B vptr + 8 B ids + 32 B hot_ @ +0x10 + 232 B cold`). On a freshly zeroed glibc `ptmalloc` arena, sequential `malloc(280)` chunks advance by **`288 B` (`288 mod 64 = 32 B`)**, placing `hot_` cleanly at `[0..32)` or `[32..64)` mod `64` with **zero cache-line straddling** (`1.000` line/node + `0.125` line/`unique_ptr` vector = **`1.125` lines/visit** predicted vs **`1.126` `L1d` misses/visit** measured in `pmu_roi.csv`).
3. By contrast, `OOP_Encapsulated`'s contiguous `SensorObject` (`272 B`, `272 mod 64 = 16 B`, `hot` at `+8`) straddles a 64 B line on **50% of objects** (**`1.500`** predicted, **`1.502` measured `L1d/visit`**, `0.957` `L2/visit` vs Poly's `0.374`, `0.1225` `DRAM/visit` vs Poly's `0.0155` — `7.9×` more DRAM fills), cutting `Encap` `IPC` to `0.619` vs fast-mode `Poly` `1.397`.

**Pipeline order & deliberate `--heap-state` (`fresh` vs `aged`) factor:**
- Across `tail` and `hybrid_breakdown`, pipeline position within the `N=250k` cell (`poly_pos 0..3`) does not uniquely determine mode (`tail` `pos=0` hit fast in runs `4, 5` and slow in run `8`; `pos=3` hit fast in run `10` and slow in runs `2, 3, 6`; `hybrid_breakdown` constructing a fresh second `OOP_Polymorphic` instance after freeing the first landed fast `777–950 µs` on all `10/10` launches). Mode depends on whether prior `SignalTable`/`RotatingBatches`/`ingest` frees coalesce cleanly in `ptmalloc` or fragment its bins.
- Controlling heap state directly with `AgedHeapGuard` (`240k` mixed `32–1984 B` allocations with `40k` scattered retained anchors):
  - **ROI PMU (`pmu_roi.csv`, isolated single-pipeline arena):** `OOP_Polymorphic` jumps **`2.31×`** from `fresh` (`612.1 µs`, `6.12%` budget, `IPC 1.397`) to `aged` (`1,412.8 µs`, `14.13%` budget, `IPC 0.617`), driven by **`2.28×` more `dTLB` misses** (`0.0721 -> 0.1644/visit`), **`2.50×` more `L2` demand misses** (`0.374 -> 0.935/visit`), and **`6.69×` more `DRAM` fills** (`0.0155 -> 0.1037/visit`), while contiguous `OOP_Encapsulated` keeps identical `dTLB` misses (`0.0663 == 0.0663`).
  - **Multi-pipeline `heap_bimodality_summary.csv` (`10` launches, `N=250k, F=1,000`):** after prior `Lookup_Only` + `RotatingBatches` + `OOP_Encapsulated` allocations inside the same binary, even `periodic_fresh` lands in the fragmented regime (`median 1,256.8 µs`, `range 1,202–1,340 µs`), worsening slightly under `periodic_aged` (`median 1,306.9 µs`, `max 1,548.9 µs`, `1.40×` slower than `OOP_Encapsulated` at `930.6 µs`).

---

## 5. ROI PMU Breakdown & ECS Fusion Iteration Ablation (`results_hardened/pmu_roi.csv`)

Measured with in-process `perf_event_open` around **only** the timed loop (`N=250,000, F=5,000`; `N=2M` run as appendix):

| `Workload / Mode` | `N` | Pipeline | `p50` (µs / % budget) | Insns / op | `IPC` | `L1d` miss/op | `L2` dmnd/op | `DRAM` fills/op | `dTLB` miss/op | Branch miss % |
|---|---:|---|---:|---:|---:|---:|---:|---:|---:|---:|
| `ingest` (warm) | `250k` | `Manual_SoA_HotCold` | `83.17` (`0.83%`) | `63.18` | `0.813` | `3.907` | `3.358` | `0.001` | `0.990` | `4.511%` |
| `ingest` (warm) | `250k` | `OOP_Encapsulated` | `101.35` (`1.01%`) | `63.18` | `0.637` | `4.424` | `4.340` | `0.024` | `2.003` | `4.524%` |
| `ingest` (warm) | `250k` | `OOP_Polymorphic` | `144.37` (`1.44%`) | `63.18` | `0.451` | `4.924` | `4.970` | `0.039` | `1.246` | `4.508%` |
| `ingest` (warm) | `250k` | `ECS_EnTT` (`*hot_pool_`) | `187.02` (`1.87%`) | `77.18` | `0.439` | `6.384` | `5.646` | `0.016` | `2.185` | `4.535%` |
| `ingest` (warm) | `250k` | `ECS_EnTT_ViewGet` | `194.25` (`1.94%`) | `77.19` | `0.423` | `6.465` | `5.605` | `0.009` | `2.264` | `4.512%` |
| `ingest` (warm) | `250k` | `ECS_EnTT_RegistryGet` | `233.42` (`2.33%`) | `124.19` | `0.562` | `6.473` | `5.581` | `0.022` | `2.297` | `2.682%` |
| `ingest` (cold) | `250k` | `Manual_SoA_HotCold` | `499.47` (`4.99%`) | `63.19` | `0.129` | `3.941` | `3.517` | `3.070` | `1.742` | `4.817%` |
| `ingest` (cold) | `250k` | `OOP_Encapsulated` | `519.34` (`5.19%`) | `63.19` | `0.124` | `4.444` | `4.598` | `3.273` | `2.122` | `4.834%` |
| `ingest` (cold) | `250k` | `OOP_Polymorphic` | `852.05` (`8.52%`) | `63.19` | `0.075` | `4.951` | `5.207` | `4.050` | `2.594` | `4.830%` |
| `ingest` (cold) | `250k` | `ECS_EnTT` | `1,144.73` (`11.45%`) | `77.19` | `0.072` | `6.425` | `5.726` | `4.829` | `2.412` | `4.761%` |
| `hybrid` (warm, `F=20k`) | `250k` | `Manual_SoA_HotCold` | `607.43` (`6.07%`) | `19.49` | `1.802` | `214k`/tick | `78.5k`/tick | `1.18k`/tick | `33.3k`/tick | `1.156%` |
| `hybrid` (warm, `F=20k`) | `250k` | `ECS_EnTT` | `1,155.43` (`11.55%`) | `27.01` | `1.315` | `254k`/tick | `112.1k`/tick | `1.96k`/tick | `46.6k`/tick | `1.124%` |
| `hybrid` (warm, `F=20k`) | `250k` | `OOP_Polymorphic` | `1,678.28` (`16.78%`) | `20.41` | `0.664` | `380k`/tick | `188.8k`/tick | `23.99k`/tick | `68.8k`/tick | `1.126%` |
| `hybrid` (warm, `F=20k`) | `250k` | `OOP_Encapsulated` | `2,486.81` (`24.87%`) | `19.49` | `0.454` | `464k`/tick | `253.6k`/tick | `49.82k`/tick | `57.1k`/tick | `1.132%` |
| `fusion` (warm) | `250k` | `Manual_SoA_HotCold` | `169.71` (`1.70%`) | **`16.00`** | **`5.039`** | `0.500` | `0.001` | `0.000` | `0.006` | `0.034%` |
| `fusion` (warm) | `250k` | `ECS_EnTT` (`range-for`) | `287.03` (`2.87%`) | **`23.00`** | `4.311` | `0.501` | `0.001` | `0.000` | `0.007` | `0.034%` |
| `fusion` (warm) | `250k` | `ECS_EnTT_PoolEach` | `288.15` (`2.88%`) | `23.00` | `4.287` | `0.501` | `0.001` | `0.000` | `0.007` | `0.034%` |
| `fusion` (warm) | `250k` | `ECS_EnTT_ViewEach` | `286.54` (`2.87%`) | `23.00` | `4.317` | `0.501` | `0.001` | `0.000` | `0.007` | `0.034%` |
| `fusion` (warm) | `250k` | ECS (tuned, page-wise) | **`177.20`** (`1.77%`) | **`16.01`** | **`4.828`** | `0.502` | `0.001` | `0.000` | `0.007` | `0.090%` |
| `fusion` (warm) | `250k` | `OOP_Encapsulated` | `1,346.05` (`13.46%`) | `16.00` | `0.619` | `1.502` | `0.957` | `0.123` | `0.066` | `0.035%` |
| `fusion` (warm) | `250k` | `OOP_Polymorphic` | `612.11` (`6.12%`) | `17.00` | `1.397` | `1.126` | `0.374` | `0.016` | `0.072` | `0.034%` |
| `fusion` (warm, aged heap) | `250k` | `OOP_Polymorphic` | `1,412.80` (`14.13%`) | `17.00` | `0.617` | `1.620` | `0.935` | `0.104` | `0.164` | `0.035%` |
| `fusion` (warm, aged heap) | `250k` | `OOP_Encapsulated` | `1,085.24` (`10.85%`) | `16.00` | `0.758` | `1.501` | `0.873` | `0.080` | `0.066` | `0.035%` |
| `fusion` (cold) | `250k` | `Manual_SoA_HotCold` | `820.71` (`8.21%`) | `16.00` | `1.002` | `0.500` | `0.002` | `0.000` | `0.008` | `0.035%` |
| `fusion` (cold) | `250k` | `ECS_EnTT` | `801.36` (`8.01%`) | `23.00` | `1.522` | `0.501` | `0.002` | `0.000` | `0.008` | `0.035%` |
| `fusion` (cold) | `250k` | `OOP_Polymorphic` | `2,489.96` (`24.90%`) | `17.00` | `0.365` | `1.127` | `0.996` | `0.016` | `0.072` | `0.036%` |
| `fusion` (cold) | `250k` | `OOP_Encapsulated` | `2,935.04` (`29.35%`) | `16.00` | `0.292` | `1.501` | `1.499` | `0.111` | `0.066` | `0.038%` |
| `fusion` (warm, appx) | `2M` | `Manual_SoA_HotCold` | `6,292.41` (`62.92%`) | `16.00` | `1.082` | `0.500` | `0.002` | `0.000` | `0.008` | `0.004%` |
| `fusion` (warm, appx) | `2M` | `ECS_EnTT` | `6,306.06` (`63.06%`) | `20.62` | `1.388` | `0.501` | `0.002` | `0.000` | `0.008` | `0.003%` |
| `fusion` (warm, appx) | `2M` | ECS (tuned, page-wise) | `5,661.97` (`56.62%`) | `13.63` | `1.011` | `0.502` | `0.002` | `0.000` | `0.008` | `0.042%` |
| `fusion` (warm, appx) | `2M` | `OOP_Polymorphic` | `28,786.59` (`287.9%`) | `17.00` | `0.251` | `1.625` | `1.497` | `0.006` | `0.072` | `0.005%` |
| `fusion` (warm, appx) | `2M` | `OOP_Encapsulated` | `26,554.17` (`265.5%`) | `16.00` | `0.257` | `1.503` | `1.508` | `0.199` | `0.066` | `0.005%` |

**Ingest instruction parity (`63.18 insns/frame`) & `ECS_EnTT` ingest misses (verified via `objdump -dC build/libsensor_core.a`):**
- `OOP_Polymorphic::process_batch`, `OOP_Encapsulated::process_batch`, and `Manual_SoA_HotCold::process_batch` measure identical **`63.18 insns/frame`** (`N=250,000, F=5,000`, `10M` frames: `631,831,442`, `631,831,252`, and `631,829,205` raw instructions) while exhibiting distinct per-pipeline `cycles`, `L1d`, `L2`, `DRAM`, and `dTLB` counts across separate ROI runs (`run_case` instantiates each pipeline independently with reset/enabled hardware PMU groups).
- Disassembly confirms why the instruction count is identical: GCC 15.2.0 devirtualizes `ConcreteCanSensorNode::on_sample` (`final` class in anonymous namespace) and emits **3 instructions** for element addressing in all three loops (`OOP_Polymorphic`: `mov 0x4(%rax),%edx; mov 0x8(%rdi),%rax; mov (%rax,%rdx,8),%rax`; `OOP_Encapsulated`: `mov 0x4(%rax),%eax; imul $0x110,%rax,%rax; add 0x8(%rdi),%rax`; `Manual_SoA_HotCold`: `mov 0x4(%rax),%eax; shl $0x5,%rax; add 0x8(%rdi),%rax`), with bit-identical hash lookup and `compute_sensor_step` instructions around them. Latency divergence on ingest (`83.17` vs `101.35` vs `144.37 µs`) comes from IPC (`0.813` vs `0.637` vs `0.451`), driven by cache/TLB misses.
- **`ECS_EnTT` ingest miss penalty (`N=250k, F=5,000`):** Warm `ECS_EnTT` incurs **`6.384` `L1d` load misses/frame** and **`5.646` `L2` demand misses/frame** (vs `3.907` / `3.358` for `Manual_SoA_HotCold` — `+2.48` `L1d` and `+2.29` `L2` misses/frame from sparse-set indirection + packed page lookup), and under `64 MiB` cold-cache flush incurs **`6.425` `L1d` / `5.726` `L2` / `4.829` `DRAM` fills/frame** (`1,144.73 µs` vs `499.47 µs`).

**Cache lines per visit, predicted vs measured** (`fusion`, warm, `N=250k`; derivation in `tests/layout_report.cpp`):

- **Distinct lines touched per visit** is the number of different 64 B lines that one visit's 32 B hot record overlaps, averaged over all visits.
- **New lines per visit (scan average)** is the number of different 64 B lines the whole contiguous scan touches, divided by the number of visits.

The **scan average** is the figure comparable to the PMU `L1d_miss / visit` counters, because a line already brought in by the previous visit does not miss again.

| Layout | Predicted distinct lines touched / visit | Predicted new lines / visit (scan average) | Measured `L1d_miss / visit` (`pmu_roi.csv`) |
|---|---|---|---|
| `Manual_SoA_HotCold` | 1.0 or 1.5 (by base address) | 0.5 | `0.500` |
| `ECS_EnTT` | 1.0 or 1.5 (by base address) | 0.5 | `0.501` |
| ECS (tuned, page-wise) | 1.0 or 1.5 (by base address) | 0.5 | `0.502` |
| `OOP_Encapsulated` | 1.5 | 1.5 | `1.502` |

- **Why `ECS_EnTT` `fusion` is `1.69×` slower than `Manual_SoA_HotCold` at `N=250k`:** Both touch `0.500–0.501` cache lines/visit, but EnTT's `storage_iterator::operator[]` executes 7 extra instructions per element (`dec rdx; mov; shr 0xa; and 0x3ff; shl 5; mov (%rcx,%rdi,8); add`, `23.00` vs `16.00` insns/elem). Iterating `pool.raw()` per 1,024-entity page (ECS (tuned, page-wise)) drops instructions to `16.01`/elem and closes latency to **`175.94 µs` (`1.03×`)**. The gap comes from EnTT's paged iterator (about 7 extra instructions per element) and closes to about 1.03× with page-wise iteration, which has the same memory traffic.

---

## 6. Branch-Heavy Latency & Miss Rates (`branch_summary.csv` & `pmu_roi.csv`)

10-launch median `p50` latencies (`µs` and `%` of 10 ms tick budget) from `branch_summary.csv` (`F = 5,000` for `N <= 250k`; `F = 20,000` for `N = 2M` appendix), paired with ROI `branch-miss %` from `pmu_roi.csv` (`F = 5,000` across all `N` including `2M`):

| `N` | `Manual_SoA_HotCold` (µs / br-miss%) | ECS (page-wise `RawPages`) (µs / br-miss%) | `ECS_EnTT` (`range-for`) (µs / br-miss%) | `OOP_Encapsulated` (µs / br-miss%) | `OOP_Polymorphic` (µs / br-miss%) |
|---:|---:|---:|---:|---:|---:|
| `1,000` | `4.90` (`0.05%`) / `7.55%` | `4.83` (`0.05%`) / `7.52%` | `6.69` (`0.07%`) / `6.26%` | `5.05` (`0.05%`) / `7.49%` | `5.57` (`0.06%`) / `7.48%` |
| `10,000` | `71.52` (`0.72%`) / `11.29%` | `71.06` (`0.71%`) / `11.16%` | `91.06` (`0.91%`) / `9.00%` | `85.60` (`0.86%`) / `11.21%` | `81.02` (`0.81%`) / `11.18%` |
| `50,000` | `321.95` (`3.22%`) / `8.82%` | `322.44` (`3.22%`) / `8.88%` | `411.55` (`4.12%`) / `7.24%` | `380.19` (`3.80%`) / `8.83%` | `380.64` (`3.81%`) / `8.83%` |
| `100,000` | `606.41` (`6.06%`) | `608.74` (`6.09%`) | `776.00` (`7.76%`) | `723.94` (`7.24%`) | `722.98` (`7.23%`) |
| `250,000` | `1,415.62` (`14.16%`) / `7.08%` | `1,428.45` (`14.28%`) / `7.08%` | `1,818.70` (`18.19%`) / `5.74%` | `2,508.36` (`25.08%`) / `7.07%` | `1,878.32` (`18.78%`) / `7.07%` |
| `2,000,000` *(appx)* | `10,913.50` (`109.1%`) / `6.41%` | **`8,648.94` (`86.5%`)** / `5.31%` | `10,250.16` (`102.5%`) / `3.87%` | `39,341.88` (`393.4%`) / `6.41%` | `24,974.34` (`249.7%`) / `6.41%` |

*(Note: page-wise `ECS_EnTT_RawPages` matches `Manual_SoA_HotCold` within `< 1%` across `1k–250k` by eliminating EnTT's `storage_iterator` overhead (`32.28–33.28` vs `43.95–44.28` insns/elem), and reaches `8,323.7 µs` in `pmu_roi.csv` / `8,648.9 µs` in `branch_summary.csv` at `N=2M` where `F=5k–20k` stale branch saturation allows `RawPages` to retire only `21.21` insns/elem vs `Manual_SoA_HotCold`'s `32.26`.)*

---

## 7. Realistic Churn (`D <= 5%, C <= 5%`, `churn_low_summary.csv`) & Break-Even Model

Headline low-density / low-churn results at `N = 250,000` (`p50` µs, `%` of 10 ms budget):

| Variant | `D=1%, C=1%` Toggle / Consume | `D=1%, C=5%` Toggle / Consume | `D=5%, C=5%` Toggle / Consume | Total (`D=5%, C=5%`) |
|---|---:|---:|---:|---:|
| `Manual_SoA_HotCold` (Flag + Full Scan) | `0.37` / `289.99` | `1.77` / `290.14` | `3.75` / `289.79` | `293.54 µs` (`2.94%`) |
| `Manual_SoA_Bitset` | `0.61` / `6.87` | `2.59` / `12.69` | `4.24` / `25.84` | `30.08 µs` (`0.30%`) |
| `Manual_SoA_IndexList` | `0.77` / **`1.36`** | `2.84` / **`1.63`** | `8.22` / **`11.12`** | **`19.34 µs`** (`0.19%`) |
| `ECS_EnTT` (Tag + View) | `2.92` / `11.62` | `12.16` / `13.15` | `50.71` / `75.38` | `126.09 µs` (`1.26%`) |
| `ECS_EnTT_FlagOnly` | `1.60` / `178.32` | `5.75` / `178.28` | `21.94` / `239.99` | `261.93 µs` (`2.62%`) |
| `ECS_EnTT_OwningGroup` | `3.67` / **`1.22`** | `18.04` / **`1.26`** | `85.74` / **`6.24`** | `91.98 µs` (`0.92%`) |
| `OOP_Encapsulated` | `0.40` / `183.11` | `1.84` / `183.35` | `8.58` / `183.54` | `192.12 µs` (`1.92%`) |
| `OOP_Polymorphic` | `0.74` / `285.48` | `3.01` / `286.59` | `13.81` / `333.14` | `346.95 µs` (`3.47%`) |

*(Extreme `D=10%–50%, C=10%–50%` matrix is archived in `results_hardened/churn_summary.csv` and `fig3b_churn_extreme_appendix.{png,pdf}`.)*

### Break-Even Model (Toggles per Consume, `N=250,000`)

One **toggle** is one channel changing alert state; one deactivate/activate pair is 2 toggles (definitions: `docs/METHODOLOGY.md` section 4). With `T` toggles between consumes, variant `v` costs `cost_v(T) = T * t_v + Q_v`, where `t_v` = toggle-phase time / toggles per tick and `Q_v` = consume time. For variant `A` with the cheaper consume and the dearer toggle:

`T* = (Q_B - Q_A) / (t_A - t_B)`: `A` wins for `T < T*`, `B` wins for `T > T*`.

Inputs are the `C=5%` columns of the table above (`churn_low_summary.csv`): `250` toggles/tick at `D=1%`, `1,250` at `D=5%`.

| Variant | `t_v` ns/toggle (`D=1%` / `D=5%`) | `Q_v` µs (`D=1%` / `D=5%`) |
|---|---|---|
| Full scan (`Manual_SoA_HotCold`) | `7.1` / `3.0` | `290.14` / `289.79` |
| Bitset | `10.4` / `3.4` | `12.69` / `25.84` |
| Index list | `11.4` / `6.6` | `1.63` / `11.12` |
| Tag view (`ECS_EnTT`) | `48.6` / `40.6` | `13.15` / `75.38` |
| Owning group | `72.2` / `68.6` | `1.26` / `6.24` |

| Comparison (first wins below `T*`) | `T*` at `D=1%` | `T*` at `D=5%` |
|---|---:|---:|
| Owning group vs index list | `6` | `79` |
| Owning group vs bitset | `185` | `301` |
| Owning group vs tag view | `506` | `2,467` |
| Owning group vs full scan | `4,439` | `4,323` |
| Tag view vs full scan | `6,665` | `5,707` |
| Index list vs bitset | `11,060` | `4,623` |
| Index list vs full scan | `67,409` | `77,928` |
| Bitset vs full scan | `84,588` | `673,342` |

Bitset and index list are cheaper than tag view in both toggle and consume at both densities, so those two comparisons have no break-even.

- **One consume per tick** (`T = 250` or `1,250`): the index list has the lowest total at `D=5%` (`19.34 µs`, table above).
- **Index list vs owning group:** the index list is `6.4×` to `10.4×` cheaper per toggle, but it does **not** dominate: the owning group's consume is cheaper, so it wins when consumes are frequent (`T < 6` at `D=1%`, `T < 79` at `D=5%`).
- **Limits:** `t_v` and `Q_v` are taken as independent of `T`. `T*` values above `1,250` are extrapolations beyond the toggle counts in these cells. `T*` values that divide by a small difference (bitset vs full scan) are very sensitive to noise.

---

## 8. Vehicle-Scale Natural-Rate Summary (`N in {100, 1,000, 10,000}`, `vehicle_scale_summary.csv`)

Realistic single-vehicle (`100–1,000` channels) and small traffic-scene (`10,000` channels) budgets under `natural`-rate periodic traffic (`F = 0.31 * N = 31, 310, 3,100` frames/10 ms tick; `31.0 Hz/ch`), measured unbatched over `10` launches × `10,000` samples (`0` noisy launches, `p50` / `p99` in `µs` and `%` of `10 ms` tick budget):

| `N` (`F_natural`) | Workload | `Manual_SoA_HotCold` (`p50` / `p99`) | `ECS_EnTT_RawPages` (`p50` / `p99`) | `ECS_EnTT` (`p50` / `p99`) | `OOP_Encapsulated` (`p50` / `p99`) | `OOP_Polymorphic` (`p50` / `p99`) |
|---:|---|---:|---:|---:|---:|---:|
| `100` (`31`) | `ingest_only` | `0.121` (`0.0012%`) / `0.141` (`0.0014%`) | `0.250` (`0.0025%`) / `0.271` (`0.0027%`) | `0.250` (`0.0025%`) / `0.271` (`0.0027%`) | `0.131` (`0.0013%`) / `0.201` (`0.0020%`) | `0.141` (`0.0014%`) / `0.211` (`0.0021%`) |
| `100` (`31`) | `fusion_tick_only` | `0.081` (`0.0008%`) / `0.101` (`0.0010%`) | `0.090` (`0.0009%`) / `0.101` (`0.0010%`) | `0.130` (`0.0013%`) / `0.220` (`0.0022%`) | `0.086` (`0.0009%`) / `0.101` (`0.0010%`) | `0.100` (`0.0010%`) / `0.121` (`0.0012%`) |
| `100` (`31`) | `hybrid_cycle` | **`0.191`** (`0.0019%`) / **`0.226`** (`0.0023%`) | `0.321` (`0.0032%`) / `0.346` (`0.0035%`) | `0.361` (`0.0036%`) / `0.401` (`0.0040%`) | `0.206` (`0.0021%`) / `0.250` (`0.0025%`) | `0.230` (`0.0023%`) / `0.301` (`0.0030%`) |
| `100` (`31`) | `branch_heavy` | `0.246` (`0.0025%`) / `0.426` (`0.0043%`) | `0.241` (`0.0024%`) / `0.446` (`0.0045%`) | `0.331` (`0.0033%`) / `0.601` (`0.0060%`) | `0.260` (`0.0026%`) / `0.461` (`0.0046%`) | `0.241` (`0.0024%`) / `0.491` (`0.0049%`) |
| `1,000` (`310`) | `ingest_only` | `1.428` (`0.0143%`) / `1.748` (`0.0175%`) | `2.740` (`0.0274%`) / `3.116` (`0.0312%`) | `2.760` (`0.0276%`) / `3.151` (`0.0315%`) | `1.603` (`0.0160%`) / `1.924` (`0.0192%`) | `1.883` (`0.0188%`) / `2.265` (`0.0226%`) |
| `1,000` (`310`) | `fusion_tick_only` | `0.761` (`0.0076%`) / `0.837` (`0.0084%`) | `0.772` (`0.0077%`) / `0.852` (`0.0085%`) | `1.182` (`0.0118%`) / `1.278` (`0.0128%`) | `0.941` (`0.0094%`) / `1.007` (`0.0101%`) | `1.227` (`0.0123%`) / `1.328` (`0.0133%`) |
| `1,000` (`310`) | `hybrid_cycle` | **`2.220`** (`0.0222%`) / **`2.645`** (`0.0265%`) | `3.642` (`0.0364%`) / `4.388` (`0.0439%`) | `4.068` (`0.0407%`) / `4.558` (`0.0456%`) | `2.565` (`0.0256%`) / `2.946` (`0.0295%`) | `3.181` (`0.0318%`) / `3.637` (`0.0364%`) |
| `1,000` (`310`) | `branch_heavy` | `4.704` (`0.0470%`) / `5.977` (`0.0598%`) | `4.699` (`0.0470%`) / `5.876` (`0.0588%`) | `6.322` (`0.0632%`) / `7.830` (`0.0783%`) | `5.035` (`0.0503%`) / `6.212` (`0.0621%`) | `5.305` (`0.0531%`) / `6.713` (`0.0671%`) |
| `10,000` (`3,100`) | `ingest_only` | `28.87` (`0.289%`) / `36.57` (`0.366%`) | `52.29` (`0.523%`) / `61.26` (`0.613%`) | `52.12` (`0.521%`) / `62.01` (`0.620%`) | `31.55` (`0.316%`) / `40.33` (`0.403%`) | `41.73` (`0.417%`) / `50.56` (`0.506%`) |
| `10,000` (`3,100`) | `fusion_tick_only` | `8.16` (`0.082%`) / `11.58` (`0.116%`) | `8.38` (`0.084%`) / `12.22` (`0.122%`) | `12.57` (`0.126%`) / `16.90` (`0.169%`) | `16.68` (`0.167%`) / `21.83` (`0.218%`) | `20.51` (`0.205%`) / `25.40` (`0.254%`) |
| `10,000` (`3,100`) | `hybrid_cycle` | **`39.40`** (`0.394%`) / **`47.12`** (`0.471%`) | `64.22` (`0.642%`) / `75.07` (`0.751%`) | `68.25` (`0.683%`) / `80.22` (`0.802%`) | `50.55` (`0.506%`) / `59.75` (`0.598%`) | `64.82` (`0.648%`) / `74.86` (`0.749%`) |
| `10,000` (`3,100`) | `branch_heavy` | `69.80` (`0.698%`) / `77.02` (`0.770%`) | **`69.21`** (`0.692%`) / **`75.15`** (`0.752%`) | `89.49` (`0.895%`) / `96.23` (`0.962%`) | `83.93` (`0.839%`) / `94.58` (`0.946%`) | `79.90` (`0.799%`) / `89.23` (`0.892%`) |

*(Shared `Lookup_Only` stage baseline: `0.090 / 0.101 µs` at `N=100`, `0.822 / 1.087 µs` at `N=1,000`, `14.10 / 19.69 µs` at `N=10,000`.)*

At realistic single-vehicle (`<= 1,000` channels) and multi-actor (`10,000` channels) scale under natural traffic rates, **all** five architectures consume **under `1.0%`** of the 10 ms real-time tick budget even at `p99` (`0.47%–0.80%` for `hybrid_cycle` at `N=10,000`), and `OOP_Encapsulated` actually outperforms `ECS_EnTT` on `hybrid_cycle` up through `N=10,000` (`50.55 µs` vs `68.25 µs`) because natural traffic emits `3,100` frames/tick where ECS random-ID sparse-set ingest overhead outweighs its L1/L2 fusion advantage.
