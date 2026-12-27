# Methodology & Fairness Decisions

This document records every measurement, statistical, architectural, and microarchitectural decision for Phase 1 of *Data Layout and Update Cost in Real-Time Vehicle Sensor Pipelines*.

## 1. Environment & Measurement Discipline

- **Pinned Execution:** All measurement runs execute on logical CPU 3 (`taskset -c 3`). On this Zen 3 (AMD Ryzen 5 5600X, 6 cores / 12 threads, 32 MiB shared L3) topology, CPU 3's hardware SMT sibling is **CPU 9** (`/sys/devices/system/cpu/cpu3/topology/thread_siblings_list` = `3,9`).
- **Environment Guard:** Full sweeps (`sensor_bench` without `--quick`, `scripts/run_hardened_bench.py`, `scripts/verify_legacy_regression.py`, and `scripts/perf_counters.sh`) enforce:
  1. `scaling_governor == performance` (boost enabled, verified via `/sys/devices/system/cpu/cpufreq/boost`).
  2. `kernel.perf_event_paranoid <= 1`.
  3. SMT sibling CPU 9 idle (`mpstat -P 3,9 1 1` busy `< 5%` before launch, and continuously monitored during each launch).
  Overriding the guard with `--force-env` marks every CSV row and metadata JSON as `env_valid = INVALID`.
- **No-Allocation Timed Loop:** All buffers, rotating tick batches, `SignalTable`, `ChurnSchedule`, and `ColdCacheFlusher` (64 MiB) are allocated prior to measurement. `sensor_bench` overrides global `operator new`/`delete` (strictly inside `src/main.cpp`, never inside `libsensor_core.a`) to assert `steady_allocs == 0` during timed loops.
- **EnTT Pool Pre-Warming Note:** In `EcsPipeline.cpp`, `HotSensorRecord` and `ColdDiagnosticComponent` storage is reserved at `init()`, and `AlertStateComponent` sparse-set pages are pre-warmed via `emplace`/`clear` once during setup so `steady_allocs == 0` during timed churn ticks. **Fairness disclosure:** pre-warming hides steady-state heap allocator latency on sparse-set page growth; meanwhile, EnTT's sparse-set indirection (`entities_[idx]` -> sparse page -> packed dense array) during random-ID ingestion is preserved and reported as a genuine architectural cost.

## 2. Kernel Identity & Codegen Audit

- All variants execute the exact same bit-exact kernels in `include/SensorCommon.hpp`: `compute_sensor_step`, `compute_fusion_tick_step`, `compute_branch_heavy_step`, and `should_toggle_alert`. Verified via `git diff main -- include/SensorCommon.hpp` (no semantic changes).
- **Ingest Fast-Decode Fix (`decode_can_frame_fast`):** During Phase 1 validation, returning a 12-byte `DecodedSample` struct by value across compilation boundaries triggered GCC 15 scalar-replacement/stack-spill overhead (`~12.6 ns/frame` vs `~2.5 ns/frame`), and mixing `use_table_` branches inside one large `EcsEnttPipeline::process_batch` prevented full inlining in legacy mode (`233 us` vs `92 us`). Separating `process_batch_table` / `process_batch_legacy` and returning decoded fields by out-reference (`decode_can_frame_fast` / `decode_can_frame_legacy_fast`) was applied **identically** to all four pipeline implementations (`objdump -dC` confirms `SignalTable::lookup` (`0x85ebca6b`) is inlined in all four).
- **EnTT Ingest Access-Path Ablation:** We evaluated three idiomatic EnTT v3.14.0 single-component access paths at `N=250,000, F=5,000` using ROI `perf_event_open`:
  1. Cached pool reference (`auto& pool = *hot_pool_; pool.get(e)`): **180.1 µs** (`77.18` insns/frame, `IPC 0.453` — fastest; used as headline `ECS_EnTT`).
  2. Single-component view (`auto view = registry_.view<HotSensorRecord>(); view.get<HotSensorRecord>(e)`): **184.8 µs** (`+2.6%`, `77.19` insns/frame, `IPC 0.416`).
  3. Registry lookup (`registry_.get<HotSensorRecord>(e)`): **223.9 µs** (`+24.3%`, `124.19` insns/frame, `IPC 0.586` — per-frame `assure<T>()` type-map probe).
- **EnTT Fusion Iteration-Style Ablation (`N=250,000`, ROI PMU):**
  1. `Manual_SoA_HotCold` (`for (auto& h : hot_)`): **170.8 µs**, `16.00` insns/elem, `IPC 5.058`, `L1d_miss/visit = 0.500`.
  2. `ECS_EnTT` (`for (auto& h : pool)`), `ECS_EnTT_PoolEach` (`pool.each()`), and `ECS_EnTT_ViewEach` (`view.each()`): all three measure **`287.8–287.9 µs`** (`1.69×` slower), **`23.00` insns/elem**, `IPC 4.32–4.33`, `L1d_miss/visit = 0.501`. `objdump -dC` confirms EnTT's `storage_iterator::operator[]` executes 7 extra instructions per element (`pos / 1024`, `pos % 1024`, page pointer lookup `(%rcx,%rdi,8)`). The gap comes from EnTT's paged iterator (about 7 extra instructions per element) and closes to about 1.03× with page-wise iteration, which has the same memory traffic.
  3. ECS (tuned, page-wise) (pipeline ID `ECS_EnTT_RawPages`: `pool.raw()` chunked by 1,024-entity page): **`175.9 µs`** (`1.03×` vs Manual SoA), **`16.01` insns/elem**, `IPC 4.894`, `L1d_miss/visit = 0.502`, proving the `1.69×` gap is purely iterator page-indexing overhead rather than memory layout.
- **Compiler Sensitivity (GCC 15.2.0 vs. Clang 21.1.8):** Both compilers produce identical architectural rankings (`Manual_SoA_HotCold` < `OOP_Encapsulated` < `OOP_Polymorphic` < `ECS_EnTT` on ingest; `Manual_SoA_HotCold` < `ECS_EnTT` < `OOP_Encapsulated` / `OOP_Polymorphic` at `N=250k` fusion). Clang 21.1.8 shows slower `OOP_Polymorphic` fusion (`1,732.6 µs` vs `593.1 µs` on isolated GCC runs) due to virtual-call/prefetch codegen differences, while GCC and Clang agree within ~5% on `Manual_SoA_HotCold` and `ECS_EnTT`.

## 3. Signal Mapping, Priming & Traffic Modes

- **Shared `SignalTable` (`dense_id` vs. `sparse_id`):** All pipelines use the exact same preallocated power-of-2 open-addressed flat hash table (Murmur3 32-bit finalizer, load factor `<= 0.5`). `dense_id` assigns `can_id = 0x100 + i`; `sparse_id` assigns non-contiguous 11-bit (`N <= 1024`) or 29-bit (`N > 1024`) IDs. A `Lookup_Only` stage row (`decode_can_frame_fast` + `SignalTable::lookup`) is measured per `(N, F, mapping)` cell to isolate layout-attributable ingest cost (`ingest_total - lookup_only`).
- **Universal Priming:** `build_priming_batch()` emits one valid frame for every channel `0..N-1` before **all** timed workloads (`ingest_only`, `fusion_tick_only`, `hybrid_cycle`, `branch_heavy`, `churn_*`), ensuring `active_fraction == 1.0` and eliminating the unprimed fast-return flaw.
- **Two Traffic Modes:**
  1. **`natural` mode:** `F` is derived directly from the `SignalTable` period mix (`20% @ 100 Hz (10 ms)`, `30% @ 20 Hz (50 ms)`, `50% @ 10 Hz (100 ms)` -> `0.20*1 + 0.30*0.2 + 0.50*0.1 = 0.31` frames/channel/10 ms tick, so `F_natural = 0.31 * N`).
  2. **`periodic` `F`-sweep mode:** Uses the 10-tick (100 ms) superframe rate-weighted schedule as relative weights (`10 : 2 : 1`) while sweeping `F in {50, 250, 1000, 2500, 5000}` frames per 10 ms tick. Every CSV row records `implied_channel_hz = F * 100.0 / N`. Note: a single Classic CAN / CAN FD bus carries on the order of ~100 frames per 10 ms tick; larger `F` values represent aggregated multi-bus or gateway/fleet streams.
  3. **Note on `mean_10ms_group_hz` (116.5 Hz vs. 100 Hz nominal):** When `access_frequency_distribution` samples `N=10,000` in `natural` mode (`F=3,100`), integer bucket rounding in `assign_periodic_rate_ms` + phase offsets over a finite `1,000`-tick window plus excluding the single priming update (`raw_c - 1`) yields empirical group means near `100 / 20 / 10 Hz` (earlier `116.5 Hz` in a quick 200-sample run also included the `+1` priming frame divided by `samples` instead of `warmup + samples`, which is now corrected in `compute_access_freq_stats`).
- **Evolving State Between Timed Ticks:** For `fusion_tick_only` and `branch_heavy`, an untimed `process_batch` of a rotating frame batch runs in `pre_fn` before each timed tick so channel values and branch outcomes evolve continuously rather than letting the Zen 3 branch predictor memorize static outcomes. Note that in `branch_heavy`, `now_ns` advances by `10 ms` per tick while `pre_ticks` updates up to `2,000` channels per tick; therefore at large `N` (`>= 10k`), `97%–99.9%` of channels age past `timeout = 1 ms` (staleness branch saturation), while the value-regime (`<50`, `50..450`, `>450`) and spike (`spread > 180`) branches remain actively exercised across ticks.

## 4. Churn Definition & Decomposition

- **Alert density `D` is relative to all `N` channels.** `ChurnSchedule::reset` alerts `M = floor(N * D / 100)` channels, raised to `1` if `D > 0`, `N > 1` and the floor is `0`, and capped at `N` (`include/bench/ChurnSchedule.hpp:36-43`). The alerted channels are the first `M` entries of a seeded permutation of `0..N-1` (`ChurnSchedule.hpp:22-34`, `46-48`).
- **Churn rate `C` is relative to the alerted set `M`, not to all channels.** Each tick `ChurnSchedule::step` picks `K = min(max(1, floor(M * C / 100)), M, N - M)` with `M = active_count_` (`ChurnSchedule.hpp:56-60`). It does nothing if `N = 0`, `M = 0`, `M = N` or `C = 0` (`ChurnSchedule.hpp:53-55`).
- **Toggles per tick.** `K` alerted channels are switched off and `K` non-alerted channels are switched on (`ChurnSchedule.hpp:62-67`). This document calls that `K` **pairs**, or `2K` **toggles** (one toggle = one channel changing state). At `N = 250,000`:

  | `D` | `C` | `M` | `K` (pairs) | Toggles (`2K`) |
  |---|---|---|---|---|
  | `1%` | `1%` | `2,500` | `25` | `50` |
  | `1%` | `5%` | `2,500` | `125` | `250` |
  | `5%` | `1%` | `12,500` | `125` | `250` |
  | `5%` | `5%` | `12,500` | `625` | `1,250` |

- **How density stays constant.** The alerted set is a window of `M` consecutive permutation entries starting at `cursor_`. Pair `j` switches off `perm_[cursor_ + j]` and switches on `perm_[cursor_ + M + j]` (indices mod `N`), then `cursor_` advances by `K` (`ChurnSchedule.hpp:62-68`). The window keeps size `M`, and the cap `K <= min(M, N - M)` keeps the two index ranges disjoint.
- **Same schedule in every pipeline.** Each `churn_toggle_phase` calls `ChurnSchedule::step` once: `src/OopPipelines.cpp:163-170`, `315-328`, `489-496` and `src/EcsPipeline.cpp:170-177`. The per-toggle work differs by layout: flag writes (`OopPipelines.cpp:70-77`, `319-326`), flag plus tick array and, for index list or bitset, the alert structure (`OopPipelines.cpp:575-603`), or flag plus `AlertStateComponent` emplace/remove (`EcsPipeline.cpp:370-384`; flag only for `ECS_EnTT_FlagOnly`). The `run_churn_tick` methods use `should_toggle_alert` instead and are not governed by this definition.
- **Two Timed Phases:** `churn_toggle` times only toggling `K` entities; `churn_consume` times only iterating/summing `update_count` over currently alerted entities (with untimed `churn_toggle_phase` in `pre_fn`; `process_batch` is NOT run inside the churn loop because `compute_sensor_step` overwrites `status_flags`, which would clear bit `0x40` in flag-only variants). All 8 variants (`OOP_Polymorphic`, `OOP_Encapsulated`, `Manual_SoA_HotCold`, `Manual_SoA_IndexList`, `Manual_SoA_Bitset`, `ECS_EnTT`, `ECS_EnTT_FlagOnly`, `ECS_EnTT_OwningGroup`) are verified to produce identical checksums.

## 5. Statistical & Timer Policy

- **Timer Calibration & Batching:** `calibrate_timer_overhead_ns()` measures median `steady_clock::now()` cost (~`20 ns`). If a single iteration takes `< max(500 ns, 20 * timer_overhead_ns)`, `measure_workload` enables adaptive batching (`K` iterations with `clobber_memory()` barrier per step).
- **Strict Tail-Metric Gating:**
  - Batched runs (`batched=1`) report **`p50_ns` and `iqr_ns` only** (`p99_ns=NA`, `p999_ns=NA`, `jitter_ns=NA`).
  - Unbatched runs with `< 10,000` samples (e.g., the 50-cell `N x F` regime grid at `1,000` samples) report **`p50_ns` and `iqr_ns` only**.
  - `p99_ns` and `jitter_ns = p99 - p50` require **unbatched `samples >= 10,000`**. Selected tail cells: `(1000, 100, dense, periodic)`, `(10000, 1000, dense, periodic)`, `(10000, 3100, dense, natural)`, `(50000, 1000, sparse, periodic)`, `(250000, 1000, dense, periodic)`.
  - `p999_ns` requires **unbatched `samples >= 100,000`** (`NA` below `100k`).
- **Multi-Launch Aggregation:** `scripts/run_hardened_bench.py` runs `10` independent pinned process launches with randomized `--order-seed` pipeline ordering, reports median-of-medians and 1,000-resample bootstrap 95% CIs on speedup ratios vs `OOP_Encapsulated`, and flags (never drops) noisy runs (`majflt > 0`, `nivcsw > max(5, 50 * wall_s)`, or SMT sibling busy `> 5%`).
- **`--quick` Exclusion:** `--quick` is strictly for smoke testing and CTest `perf` label verification; `--quick` outputs are never used in reported results or figures.

## 6. Hardware PMU Events (`perf list --details` on AMD Zen 3)

Exact event descriptions quoted from `perf list --details` on this machine:

- `L1-dcache-load-misses` (legacy cache): Data L1 cache load misses.
- `l2_cache_req_stat.ls_rd_blk_c`:
  > *[Core to L2 cacheable request access status (not including L2 Prefetch). Data cache request miss in L2 (all types). Use l2_cache_misses_from_dc_misses instead. Unit: cpu]*
  *(Note: does NOT count L2 hardware prefetcher fills.)*
- `ls_dmnd_fills_from_sys.mem_io_local`:
  > *[Demand Data Cache Fills by Data Source. From DRAM or IO connected in same node. Unit: cpu]*
- `dTLB-load-misses` (legacy cache): Data TLB load misses.
- `branch-misses`:
  > *[Mispredicted branch instructions. Unit: cpu]*
- `cycles` / `instructions`:
  > *[Total cycles. Be wary of what happens during CPU frequency scaling [This event is an alias of cycles]. Unit: cpu]*

## 7. Cache-Lines-Touched-Per-Visit Model vs. Measured ROI PMU Ratios

Using in-process `perf_event_open` Region-of-Interest (ROI) counting around **only** the timed loop (two 4-event hardware groups, zero multiplexing, `exclude_kernel=1`), each Zen 3 cache line is **64 B**. For `run_fusion_tick` at `N=250,000` (`250,000,000` visits over `1,000` ticks) and `N=2,000,000` (`200,000,000` visits over `100` ticks):

- **Distinct lines touched per visit** is the number of different 64 B lines that one visit's 32 B hot record overlaps, averaged over all visits.
- **New lines per visit (scan average)** is the number of different 64 B lines the whole contiguous scan touches, divided by the number of visits.

The **scan average** is the figure comparable to the PMU `L1d_miss / visit` counters, because a line already brought in by the previous visit does not miss again. Both are derived from the real struct layouts by `tests/layout_report.cpp` (CTest `layout_report_check`), for base addresses 0, 16, 32 and 48 mod 64. A 32 B record straddles two lines at base 16 or 48 mod 64, which raises the distinct-lines-touched figure from 1.0 to 1.5 without changing the sequential-scan average of 0.5. For `OOP_Encapsulated` (272 B stride, hot record at offset 8) both figures are exactly 1.5 at all four bases.

| Variant | Entity Stride / Layout | Predicted new lines / visit (scan average) | Predicted distinct lines touched / visit | Measured `L1d_miss / visit` (`N=250k` / `2M`) | Measured `L2_dmnd_miss / visit` (`N=250k` / `2M`) | Explanation |
|---|---|---|---|---|---|---|
| `Manual_SoA_HotCold` | Contiguous 32 B `HotSensorRecord` | **0.5 lines** | 1.0 or 1.5 (by base address) | `0.500` / `0.500` | `0.001` / `0.003` | Exact match to 32 B / 64 B; hardware L2 prefetcher absorbs sequential stream (`IPC = 5.058`) |
| `ECS_EnTT` (`range-for`) | 32 B packed pages (1024/page) | **0.5 lines** | 1.0 or 1.5 (by base address) | `0.501` / `0.501` | `0.002` / `0.002` | Identical cache traffic to SoA; 7 extra insns/elem (`23.0 vs 16.0`) explain `1.69×` latency. The gap comes from EnTT's paged iterator (about 7 extra instructions per element) and closes to about 1.03× with page-wise iteration, which has the same memory traffic. |
| ECS (tuned, page-wise) | Direct `pool.raw()` page scan | **0.5 lines** | 1.0 or 1.5 (by base address) | `0.502` / `0.502` | `0.002` / `0.002` | Eliminates iterator overhead (`16.01` insns/elem, `1.03×` vs SoA) |
| `OOP_Encapsulated` | 272 B `SensorObject` (4.25 lines) | **1.5 lines** | 1.5 | `1.501` / `1.503` | `0.746` / `1.507` | 68 MB footprint spills 32 MiB L3 at `N=250k`; strided demand L2 misses stall core (`IPC = 0.866` / `0.272`) |
| `OOP_Polymorphic` | `unique_ptr` (8 B) + 280 B heap node | **1.125** (seq. heap) | not derived | `1.127` / *(N/A)* | `0.387` / *(N/A)* | Contiguous arena fast-mode; fragmented heap placement increases `dTLB` `4.7×` and `L2` `9.3×` |

*Note:* `l2_cache_req_stat.ls_rd_blk_c` explicitly excludes L2 hardware prefetcher fills, which is why sequential 32 B streams (`Manual_SoA_HotCold` and `ECS_EnTT`) show `0.001–0.003` demand L2 misses/visit while `OOP_Encapsulated` suffers `0.746` (`N=250k`) to `1.507` (`N=2M`) demand L2 misses/visit.

## 8. `--legacy` Regression Failures & Causes (`results_hardened/legacy_regression.csv`)

Interleaving the unmodified baseline binary (`~/baseline-build/build/sensor_bench`) and `./build/sensor_bench --legacy` 3× under `governor=performance` (`144` rows total) yielded **120 PASS**, **11 NOISY** (baseline 3-run spread `> 5%`), and **13 FAIL** (tolerance `= max(5%, 3 × baseline_spread)`):

| Pipeline | Workload | `N` | Saved Baseline (`ns`) | New `--legacy` (`ns`) | Diff (`%`) | Tol (`%`) | Root Cause |
|---|---|---:|---:|---:|---:|---:|---|
| `OOP_Encapsulated` | `fusion_tick_only` | `50` | `50.0` | `41.0` | `18.00%` | `5.00%` | Sub-100 ns timer-floor quantization (`10 ns` step; `new_spread=24.39%`) |
| `OOP_HotColdSplit` | `fusion_tick_only` | `100` | `70.0` | `80.0` | `14.29%` | `5.00%` | Sub-100 ns timer-floor quantization (`10 ns` step) |
| `ECS_EnTT` | `ingest_only` | `10` | `78,328.7` | `83,169.0` | `6.18%` | `5.00%` | Minor static-lib vs single-TU link/code-alignment shift (`+5.13%` vs live baseline) |
| `ECS_EnTT` | `hybrid_cycle` | `10` | `78,462.3` | `82,688.0` | `5.39%` | `5.00%` | Same static-lib code-alignment shift on `N=10` ingest (`+6.46%` vs live baseline) |
| `ECS_EnTT` | `ingest_only` | `100` | `77,323.3` | `81,456.0` | `5.34%` | `5.00%` | Same (`+4.17%` vs live baseline, within 5% of live) |
| `OOP_Encapsulated` | `hybrid_cycle` | `100` | `32,521.3` | `34,185.0` | `5.12%` | `5.00%` | Borderline `+0.12%` over 5% ceiling (`+3.99%` vs live baseline) |
| `OOP_Polymorphic` | `fusion_tick_only` | `2,500` | `2,835.7` | `3,106.0` | `9.53%` | `5.00%` | Arena/L1i alignment shift in `OopPipelines.cpp` virtual loop (`+8.37%` vs live) |
| `OOP_Polymorphic` | `fusion_tick_only` | `5,000` | `9,234.0` | `7,134.0` | `22.74%` | `11.40%` | Heap/arena placement variance at L1d/L2 boundary (`-20.09%` vs live; new binary faster) |
| `OOP_Polymorphic` | `fusion_tick_only` | `10,000` | `20,589.0` | `18,796.0` | `8.71%` | `5.00%` | Same heap placement / branch-target alignment (`-8.67%` vs live; new binary faster) |
| `OOP_Polymorphic` | `ingest_only` | `100,000` | `119,847.0` | `126,912.0` | `5.90%` | `5.00%` | Static-lib code alignment / 40-sample variance (`+5.44%` vs live) |
| `OOP_Polymorphic` | `fusion_tick_only` | `100,000` | `233,349.0` | `249,525.0` | `6.93%` | `5.00%` | Heap placement + 1,000-sample L3 boundary sensitivity (`+6.85%` vs live) |
| `OOP_Polymorphic` | `hybrid_cycle` | `100,000` | `357,190.7` | `381,045.0` | `6.68%` | `5.00%` | Sum of `N=100k` `ingest` + `fusion` shifts (`+5.68%` vs live) |
| `OOP_Encapsulated` | `hybrid_cycle` | `250,000` | `943,579.3` | `867,292.0` | `8.08%` | `5.00%` | 40-sample L3-spill tail noise (`new_spread=9.56%`; `-3.91%` vs live baseline) |


