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
- **EnTT Ingest Access-Path Ablation:** We evaluated three idiomatic EnTT v3.14.0 single-component access paths at `N=250,000, F=5,000`:
  1. Cached pool reference (`auto& pool = *hot_pool_; pool.get(e)`): **185.0 µs** (fastest; used as headline `ECS_EnTT`).
  2. Single-component view (`auto view = registry_.view<HotSensorRecord>(); view.get<HotSensorRecord>(e)`): **193.0 µs** (`+4.3%`).
  3. Registry lookup (`registry_.get<HotSensorRecord>(e)`): **227.7 µs** (`+23.1%`, per-frame `assure<T>()` type-map probe).
- **Compiler Sensitivity (GCC 15.2.0 vs. Clang 21.1.8):** Both compilers produce identical architectural rankings (`Manual_SoA_HotCold` < `OOP_Encapsulated` < `OOP_Polymorphic` < `ECS_EnTT` on ingest; `Manual_SoA_HotCold` < `ECS_EnTT` < `OOP_Encapsulated` / `OOP_Polymorphic` at `N=250k` fusion). Clang 21.1.8 shows slightly higher `OOP_Polymorphic` (`1.73 ms` vs `0.59 ms` on GCC at `N=250k` fusion due to virtual-call/prefetch codegen differences) while GCC and Clang agree within ~5% on `Manual_SoA_HotCold` and `ECS_EnTT`.

## 3. Signal Mapping, Priming & Traffic Modes

- **Shared `SignalTable` (`dense_id` vs. `sparse_id`):** All pipelines use the exact same preallocated power-of-2 open-addressed flat hash table (Murmur3 32-bit finalizer, load factor `<= 0.5`). `dense_id` assigns `can_id = 0x100 + i`; `sparse_id` assigns non-contiguous 11-bit (`N <= 1024`) or 29-bit (`N > 1024`) IDs. A `Lookup_Only` stage row (`decode_can_frame_fast` + `SignalTable::lookup`) is measured per `(N, F, mapping)` cell to isolate layout-attributable ingest cost (`ingest_total - lookup_only`).
- **Universal Priming:** `build_priming_batch()` emits one valid frame for every channel `0..N-1` before **all** timed workloads (`ingest_only`, `fusion_tick_only`, `hybrid_cycle`, `branch_heavy`, `churn_*`), ensuring `active_fraction == 1.0` and eliminating the unprimed fast-return flaw.
- **Two Traffic Modes:**
  1. **`natural` mode:** `F` is derived directly from the `SignalTable` period mix (`20% @ 100 Hz (10 ms)`, `30% @ 20 Hz (50 ms)`, `50% @ 10 Hz (100 ms)` -> `0.20*1 + 0.30*0.2 + 0.50*0.1 = 0.31` frames/channel/10 ms tick, so `F_natural = 0.31 * N`).
  2. **`periodic` `F`-sweep mode:** Uses the 10-tick (100 ms) superframe rate-weighted schedule as relative weights (`10 : 2 : 1`) while sweeping `F in {50, 250, 1000, 2500, 5000}` frames per 10 ms tick. Every CSV row records `implied_channel_hz = F * 100.0 / N`. Note: a single Classic CAN / CAN FD bus carries on the order of ~100 frames per 10 ms tick; larger `F` values represent aggregated multi-bus or gateway/fleet streams.
  3. **Note on `mean_10ms_group_hz` (116.5 Hz vs. 100 Hz nominal):** When `access_frequency_distribution` samples `N=10,000` in `natural` mode (`F=3,100`), integer bucket rounding in `assign_periodic_rate_ms` + phase offsets over a finite `1,000`-tick window plus excluding the single priming update (`raw_c - 1`) yields empirical group means near `100 / 20 / 10 Hz` (earlier `116.5 Hz` in a quick 200-sample run also included the `+1` priming frame divided by `samples` instead of `warmup + samples`, which is now corrected in `compute_access_freq_stats`).
- **Evolving State Between Timed Ticks:** For `fusion_tick_only` and `branch_heavy`, an untimed `process_batch` of a rotating frame batch runs in `pre_fn` before each timed tick so channel values and branch outcomes evolve continuously rather than letting the Zen 3 branch predictor memorize static outcomes. Note that in `branch_heavy`, `now_ns` advances by `10 ms` per tick while `pre_ticks` updates up to `2,000` channels per tick; therefore at large `N` (`>= 10k`), `97%–99.9%` of channels age past `timeout = 1 ms` (staleness branch saturation), while the value-regime (`<50`, `50..450`, `>450`) and spike (`spread > 180`) branches remain actively exercised across ticks.

## 4. Churn Definition & Decomposition

- **Decoupled Alert Density (`D`) and Churn Rate (`C`):** `ChurnSchedule` initializes a deterministic permutation of `0..N-1` and sets `M = floor(N * D / 100)` channels to alerted (`D in {1%, 10%, 50%}`). On each `churn_toggle_phase(C)` tick, `K = max(1, floor(M * C / 100))` active channels are deactivated and `K` inactive channels are activated via a sliding window over the permutation, holding alert density `M / N` strictly constant across ticks (`C in {1%, 10%, 50%}`).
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

## 7. Cache-Lines-Touched-Per-Visit Model vs. Measured PMU Ratios

Each cache line on Zen 3 is **64 B**. For `run_fusion_tick` (linear scan over `N` channels, where `HotSensorRecord` = 32 B, `SensorObject` = 272 B, `ConcreteCanSensorNode` = 280 B + 8 B `unique_ptr`, and EnTT stores packed `HotSensorRecord` in 1024-entity pages):

| Variant | Entity Stride / Layout | Theoretical Cache Lines / Visit | Measured `L1d_miss / visit` (`N=250k` / `2M`) | Measured `L2_dmnd_miss / visit` (`N=250k` / `2M`) | Explanation |
|---|---|---|---|---|---|
| `Manual_SoA_HotCold` | Contiguous 32 B `HotSensorRecord` | **0.50 lines** (2 sensors / 64 B line) | `0.587` / `0.752` | `0.042` / `0.048` | Sequential hardware prefetcher hides L2/DRAM latency (`IPC = 3.51` at `N=250k`) |
| `ECS_EnTT` | Contiguous 32 B `HotSensorRecord` (packed pool, page-chunked) | **0.50 lines** + rare page-hop | `0.615` / `0.775` | `0.060` / `0.047` | Matches SoA memory traffic; extra instructions from sparse-set page iterator (`IPC = 3.04`) |
| `OOP_Encapsulated` | Contiguous 272 B `SensorObject` (4.25 lines stride; touches hot + flags) | **1.00–2.00 lines** touched (4.25 lines stride wastes L1/L2 lines) | `1.630` / `1.865` | `0.816` / `1.709` | 68 MB total footprint spills 32 MiB L3 at `N=250k`; strided L2 demand misses stall pipeline (`IPC = 0.79` / `0.38`) |
| `OOP_Polymorphic` | `vector<unique_ptr>` (8 B) -> heap-allocated 280 B node | **1.125–2.125 lines** + pointer chase | `1.242` / *(N/A)* | `0.464` / *(N/A)* | Sequential heap allocation gives quasi-stride; vtable indirect branch + extra pointer indirection (`IPC = 1.06`) |

*Note:* `l2_cache_req_stat.ls_rd_blk_c` explicitly excludes L2 hardware prefetcher fills, which is why sequential 32 B streams (`Manual_SoA_HotCold` and `ECS_EnTT`) show `0.042–0.060` demand L2 misses/visit while `OOP_Encapsulated` (whose 272 B stride defeats adjacent-line prefetch efficiency and spills L3) suffers `0.816` (`N=250k`) to `1.709` (`N=2M`) demand L2 misses/visit.

