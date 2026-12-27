# SensorLayoutBenchmark

Data Layout and Update Cost in Real-Time Vehicle Sensor Pipelines: A Simulation-Driven Benchmark of Object-Oriented, Manual SoA and ECS Designs on ROS 2 and Gazebo

Final year project. Phase 1 (the benchmark itself) is finished and its results are frozen. The simulation parts (Gazebo, ROS 2, sockets) are planned and not built yet. See [Status](#status).

In this project "SoA" always means struct of arrays, a memory layout. It has nothing to do with service-oriented architecture.

## What this project does

A vehicle receives a steady stream of small CAN style frames. For every channel (a signal such as wheel speed) the software keeps a small state record, updates it when a frame arrives, and runs a periodic pass over all channels that produces a fused value and flags stale readings. This repository runs that job with several different memory layouts and measures how long each one takes inside a fixed 10 ms tick.

All variants run the same arithmetic. The shared update rules live in `include/SensorCommon.hpp`, and every variant is checked to produce identical output before any timing is done. Only the way data is laid out in memory differs.

Main variants:

| Name in code | Shown in reports as | Layout |
|---|---|---|
| `OOP_Polymorphic` | OOP, pointer per object | One heap object per channel, held in a vector of `unique_ptr` |
| `OOP_Encapsulated` | OOP, contiguous | One vector of 272 byte objects, hot and cold fields together |
| `Manual_SoA_HotCold` | Manual SoA hot/cold | One array of 32 byte hot records, a separate array of cold data |
| `ECS_EnTT` | ECS (EnTT) | EnTT 3.14.0 registry, hot and cold data as separate components |

Further variants exist for specific experiments: `Manual_SoA_IndexList` and `Manual_SoA_Bitset` (alert tracking), `ECS_EnTT_FlagOnly` and `ECS_EnTT_OwningGroup` (alert tracking in EnTT), `ECS_EnTT_RawPages` (shown as "ECS (tuned, page-wise)", iterates the EnTT pool one page at a time), and `ECS_EnTT_ViewGet` and `ECS_EnTT_RegistryGet` (different ways to look up a component during ingest).

Research question: how do update cost and tail latency change with layout, as the number of channels, the number of frames per tick, the rate of alert changes and the cache situation change, and how much of a layout difference is still visible once the work is part of a full pipeline?

## Status

| Phase | Content | State |
|---|---|---|
| 1 | Benchmark, test suite, methodology, frozen results | Finished |
| 2 | Gazebo scenario, bridge node, recorded candump traces replayed through `CandumpReplaySource` | Not started |
| 3 | SocketCAN source on `vcan0`, tick scheduler, per-stage latency, deadline misses | Not started |
| 4 | ROS 2 node, live dashboard, Gazebo demo, comparison of benchmark and full pipeline | Not started |
| 5 | Optional: tracked object entities with natural churn, a source carrying structured (service-oriented) messages | Not started |

Every result in this repository comes from synthetic traffic generated in memory. No Gazebo, ROS 2, socket or real vehicle data has been used yet. The word "simulation-driven" in the title describes the goal of Phases 2 to 4.

## Main results of Phase 1

Machine: AMD Ryzen 5 5600X (Zen 3, 6 cores, 32 MiB L3), Ubuntu 26.04, GCC 15.2.0, EnTT 3.14.0. Each result is the median of 10 separate process launches, pinned to one core. Full tables are in [docs/PHASE1_FINDINGS.md](docs/PHASE1_FINDINGS.md). Source files are in `results_hardened/`.

| Question | Result | Source |
|---|---|---|
| Does layout matter for one vehicle? | No. With realistic traffic and up to 10,000 channels, all five variants stay under 1% of the 10 ms tick, even at p99. For the combined ingest and fusion cycle at 10,000 channels, p99 is 0.47% to 0.80% of the tick. `OOP_Encapsulated` is faster than `ECS_EnTT` on that cycle (50.55 µs against 68.25 µs). | `vehicle_scale_summary.csv` |
| How many channels fit in the tick? | Largest channel count whose p99 for the combined cycle stays under 10% of the tick (1,000 µs), at 1,000 frames per tick: Manual SoA 700,000. ECS tuned 637,500. `ECS_EnTT` 550,000. `OOP_Encapsulated` 195,000. `OOP_Polymorphic` 190,000, and this one depends on heap state. | `headroom_summary.csv` |
| Why do layouts differ? | New cache lines touched per visit during a scan: predicted 0.5 for the 32 byte layouts and 1.5 for `OOP_Encapsulated`. Measured L1d misses per visit: 0.500, 0.501, 0.502 and 1.502. | `pmu_roi.csv`, `tests/layout_report.cpp` |
| Why is `ECS_EnTT` slower than manual SoA in the fusion pass? | At 250,000 channels it takes 287.03 µs against 169.71 µs (1.69 times), with the same cache traffic. EnTT's iterator executes 23 instructions per element against 16. Iterating raw pages brings it to 177.20 µs and 16.01 instructions. | `pmu_roi.csv` |
| Why is `ECS_EnTT` slower at ingest? | At 250,000 channels and 5,000 frames per tick: 187.02 µs against 83.17 µs (2.25 times). It runs 77.18 instructions per frame against 63.18 and has more cache misses (6.384 against 3.907 L1d misses per frame). The lookup code is inlined in all variants. | `pmu_roi.csv` |
| Are ingest and fusion additive? | Not always. At 250,000 channels and 20,000 frames per tick, `OOP_Encapsulated` needs 2,569.6 µs for the combined cycle against 1,612.8 µs for the two stages measured alone (+59%). Its 68 MB working set is 2.1 times the L3 cache, so the fusion pass pushes out what the next ingest needs. Manual SoA and `ECS_EnTT` stay close to the sum of their stages. | `hybrid_breakdown_summary.csv` |
| What happens with cold caches? | Fusion at 250,000 channels after a 64 MiB cache flush: Manual SoA 820.71 µs, `ECS_EnTT` 801.36 µs, `OOP_Polymorphic` 2,489.96 µs, `OOP_Encapsulated` 2,935.04 µs. Without cached data, `ECS_EnTT` matches manual SoA. | `pmu_roi.csv` |
| Branch heavy anomaly filtering | Manual SoA leads `OOP_Encapsulated` by 1.18 to 1.20 times from 10,000 to 100,000 channels and by 1.77 times at 250,000 (1,415.62 µs against 2,508.36 µs). | `branch_summary.csv` |
| Alert tracking cost | At 250,000 channels with 5% of channels alerted and 1,250 state changes per tick, toggle plus consume per tick: index list 19.34 µs, owning group 91.98 µs, `ECS_EnTT` tag and view 126.09 µs, full scan 293.54 µs. Adding or removing an EnTT tag costs 13.5 times more than flipping a flag (50.71 µs against 3.75 µs). The owning group beats the index list only when fewer than 79 changes happen per consume (6 at 1% density). | `churn_low_summary.csv`, `docs/churn_per_toggle.md` |
| Tail latency | Fusion p99 over p50 with at least 10,000 unbatched samples: `OOP_Encapsulated` 1.30 at 10,000 channels and 1.40 at 250,000. Manual SoA 1.47 and 1.15. `ECS_EnTT` 1.32 and 1.09. An earlier ratio of 3.8 for `OOP_Encapsulated` was not reproduced. | `tail_summary.csv` |
| Where does `ECS_EnTT` overtake `OOP_Encapsulated`? | It depends on frames per tick. At 20,000 frames per tick, only at 250,000 channels. At 50 frames per tick, from 5,000 channels, where it is 1.26 times faster (7.64 µs against 9.63 µs, about 0.1% of the tick). | `bridge_summary.csv`, `regime_summary.csv` |

## What these results do not show

- One machine, one operating system, one main compiler (GCC 15.2.0). A Clang 21.1.8 build exists for checks, see `results_hardened/COMMANDS.md`.
- The traffic is generated in memory. It imitates periodic CAN messages at 10, 20 and 100 Hz but is not recorded from a vehicle or a simulator.
- N means tracked channels. A single vehicle has hundreds to a few thousand. Results above 10,000 channels describe aggregated or fleet scale and should not be read as single vehicle results.
- `OOP_Polymorphic` is probably not a virtual call benchmark. GCC removes the virtual call because the class is `final`, so the variant measures one heap object per channel. Its fusion time also depends on heap state (about 583 µs in a fresh heap, about 1,133 µs in a fragmented one at 250,000 channels). Report it as a range.
- `OOP_Encapsulated` has a 272 byte stride with the hot record at offset 8, so half of its objects straddle two cache lines. No variant with the hot record first at an aligned offset is included.
- EnTT storage is reserved and pre-warmed before timing, which hides allocation cost. The disclosure is in `docs/METHODOLOGY.md`.
- Subtracting the lookup stage from ingest time gives an estimate, because the processor overlaps the two.
- At 2,000,000 channels in the branch heavy appendix, the page-wise ECS variant is faster than manual SoA. The explanation in the findings document is that stale readings skip work, and it should be treated as an appendix result.
- In the legacy regression check against the original code, 120 rows pass, 11 are too noisy to judge and 13 differ by more than the tolerance. Causes are listed in `docs/METHODOLOGY.md`, section 8.

## Figures

All figures are drawn from the CSV files in `results_hardened/` by the scripts in `scripts/`.

![Crossover latency](figures/fig1_crossover_latency.png)

![Tail latency and jitter](figures/fig2_tail_latency_jitter.png)

![Stress cases](figures/fig3_stress_cases.png)

![Branch heavy work and cache behaviour](figures/fig4_branch_cache_regime.png)

![Regime map](figures/fig5_regime_map_heatmap.png)

![Churn, extreme settings (appendix)](figures/fig3b_churn_extreme_appendix.png)

## Requirements

- Linux with CMake 3.20 or newer and a C++20 compiler. Tested with GCC 15.2.0 and Clang 21.1.8 on Ubuntu 26.04.
- Internet access for the first configure step. EnTT 3.14.0 is fetched by CMake. yaml-cpp 0.8.0 is used from the system if present and fetched otherwise.
- For measurement runs: `perf` and `mpstat`.
- For plots: Python 3 with the packages in `requirements.txt` (pandas, numpy, matplotlib, seaborn).

```
sudo apt install build-essential cmake ninja-build libyaml-cpp-dev sysstat linux-tools-common linux-tools-generic
python3 -m venv .venv
. .venv/bin/activate
pip install -r requirements.txt
```

## Build and test

The core library (`sensor_core`) and the benchmark program (`sensor_bench`) do not depend on ROS 2. Build them in a shell where ROS is not sourced (`ROS_DISTRO` unset).

```
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
ctest --test-dir build -L correctness --output-on-failure
```

The `correctness` tests cover output equality of all variants (including 250,000 channels and a hand checked small trace), the signal table, the frame sources, the timer and metrics code, and the cache line derivation in `tests/layout_report.cpp`. A `perf` test label holds one short smoke test.

## Measurement environment

Full runs check the following and refuse to start otherwise:

- CPU frequency governor is `performance`
- `kernel.perf_event_paranoid` is 1 or lower
- the SMT sibling of the measurement core is idle (below 5% busy)

These settings reset on reboot. To set them:

```
sudo cpupower frequency-set -g performance
sudo sysctl -w kernel.perf_event_paranoid=1
```

The scripts use core 3 and its SMT sibling, core 9, which is specific to the machine used here. On another machine, find the sibling with `cat /sys/devices/system/cpu/cpu3/topology/thread_siblings_list` and pass the right numbers with `--core` and `--sibling`. The option `--force-env` skips the checks and marks every output row `INVALID`. Use it only for debugging.

## Running the benchmark

```
./build/sensor_bench --estimate
taskset -c 3 ./build/sensor_bench --quick --mode all --out /tmp/smoke.csv
```

`--quick` is only for checking that things run. Quick results are never used in reports.

Usage of `sensor_bench`:

```
sensor_bench [options]
  --legacy [--stress | --single PIPE WL N F]
  --mode <all|regime|tail|churn|churn_low|branch|cold|bridge|headroom|hybrid_breakdown|heap_bimodality|vehicle_scale|pmu_roi|single|estimate>
  --mapping <dense|sparse|both>  --traffic <periodic|natural>
  --pipelines <csv>  --order-seed <u64>  --run-id <u32>
  --samples <u32>  --regime-samples <u32>  --headroom-pct <pct>  --heap-state <fresh|aged|both>
  --cold-cache  --quick  --appendix-stress  --force-env  --estimate
```

| Mode | What it measures |
|---|---|
| `all` | Default sweep over channel counts |
| `regime` | Grid of channel count and frames per tick |
| `tail` | p99 latency with at least 10,000 unbatched samples |
| `churn` | Alert state changes, including extreme settings |
| `churn_low` | Alert state changes at realistic settings (up to 5% density and 5% change) |
| `branch` | Branch heavy anomaly filtering |
| `cold` | Same workloads after flushing 64 MiB of cache |
| `bridge` | Revised harness at 20,000 frames per tick, for comparison with the original code |
| `headroom` | Largest channel count that keeps p99 under a chosen share of the tick |
| `hybrid_breakdown` | Time per stage inside the combined cycle |
| `heap_bimodality` | `OOP_Polymorphic` with a fresh and an aged heap |
| `vehicle_scale` | 100, 1,000 and 10,000 channels at natural traffic rates |
| `pmu_roi` | Hardware counters read around the timed loop only |
| `single` | One pipeline and workload, for use under `perf stat` |
| `estimate` | Prints the expected runtime of the full suite |

`--legacy` reproduces the behaviour of the original code (uniform random IDs, 20,000 frames per tick) so old results can be compared.

## Reproducing the frozen results

The exact commands are in [results_hardened/COMMANDS.md](results_hardened/COMMANDS.md). In short, each mode is run for 10 launches by a driver script that pins the process, randomises the pipeline order, and watches the sibling core:

```
python3 scripts/run_hardened_bench.py --mode regime --launches 10 --core 3 --sibling 9 --out-dir results_hardened
python3 scripts/run_hardened_bench.py --mode tail   --launches 10 --core 3 --sibling 9 --out-dir results_hardened
```

Repeat with the other modes in the table above. Hardware counters are collected with:

```
taskset -c 3 ./build/sensor_bench --mode pmu_roi --appendix-stress --out results_hardened/pmu_roi.csv
./scripts/perf_counters.sh build/sensor_bench results_hardened
```

The comparison with the original code needs the original commit (`249f868`) built in a second directory:

```
git worktree add ~/baseline-build 249f868
cmake -S ~/baseline-build -B ~/baseline-build/build -DCMAKE_BUILD_TYPE=Release
cmake --build ~/baseline-build/build -j"$(nproc)"
python3 scripts/verify_legacy_regression.py --out results_hardened/legacy_regression.csv
```

Check that the stored results are unchanged. The checksum file lists bare file names, so run the check from inside the folder:

```
cd results_hardened
sha256sum -c SHA256SUMS
cd ..
```

Draw the figures from the CSV files:

```
mkdir -p figures
python3 scripts/plot_figures.py --dir results_hardened --out-dir figures
python3 scripts/plot_stress_figures.py --dir results_hardened --out-dir figures
python3 scripts/plot_regime_map.py --dir results_hardened --out-dir figures
python3 scripts/plot_branch_cache_regime.py --dir results_hardened --perf-csv results_hardened/pmu_roi.csv --out-dir figures
```

## Repository layout

| Path | Content |
|---|---|
| `include/SensorCommon.hpp` | Frame type, 32 byte hot record, shared update rules, pipeline interface |
| `include/bench/` and `src/` | Signal table, frame sources, churn schedule, metrics, hardware counters, output equality check, and the pipelines (`OopPipelines.cpp`, `EcsPipeline.cpp`) |
| `src/main.cpp` | The `sensor_bench` program, including its allocation counter |
| `config/signals_default.yaml` | Default signal table (CAN ID to channel, message period) |
| `tests/` | Correctness tests and the cache line report |
| `scripts/` | Run driver, legacy regression check, counter script, plotting scripts, churn cost table |
| `docs/METHODOLOGY.md` | Every fairness and measurement decision |
| `docs/PHASE1_FINDINGS.md` | Full results with the file behind every number |
| `docs/churn_per_toggle.md` | Generated table of cost per alert state change |
| `results_baseline/` | Results of the original code, measured on this machine |
| `results_hardened/` | Frozen Phase 1 results, `SHA256SUMS`, `COMMANDS.md` |
| `figures/` | Figures drawn from the CSV files |

## Roadmap

Phase 2 records a Gazebo driving scenario as a CAN trace and replays it through the existing benchmark, so the traffic comes from a simulation. Later phases add a live source on `vcan0`, a fixed rate tick scheduler, and a ROS 2 node with a dashboard. These phases need ROS 2 Lyrical and Gazebo Jetty, and `export GZ_IP=127.0.0.1` on the development machine for Gazebo transport. They will be built as a separate package so the core library stays free of ROS.

## More documentation

- [docs/METHODOLOGY.md](docs/METHODOLOGY.md): environment, timing rules, churn definition, hardware counter events, cache line model, legacy regression failures
- [docs/PHASE1_FINDINGS.md](docs/PHASE1_FINDINGS.md): original claims against revised results, with source files
