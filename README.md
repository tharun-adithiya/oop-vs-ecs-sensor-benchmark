# SensorLayoutBenchmark

**Data Layout and Update Cost in Real-Time Vehicle Sensor Pipelines: A Simulation-Driven Benchmark of Object-Oriented, Manual SoA and ECS Designs on ROS 2 and Gazebo**

## Build (Plain CMake, No ROS Sourced)

Core library (`sensor_core`) and benchmark executable (`sensor_bench`) have **zero ROS 2 dependency** and must be built/run in a clean shell without ROS sourced (`ROS_DISTRO` unset):

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j6
ctest --test-dir build -L correctness --output-on-failure
```

*(Note: for future Phase 2–4 Gazebo/ROS 2 transport nodes, `export GZ_IP=127.0.0.1` is required on this machine for Gazebo transport.)*

## Measurement Environment Preconditions

All final measurements are pinned to logical CPU 3 (`taskset -c 3`), whose Zen 3 SMT sibling is CPU 9 (`mpstat -P 3,9`). Full sweeps and `--legacy` regression checks enforce:
- `scaling_governor == performance` (boost enabled)
- `kernel.perf_event_paranoid <= 1`
- SMT sibling CPU 9 idle (`< 5%` busy)

Pass `--force-env` only for debugging (marks CSV rows and `.meta.json` as `env_valid=INVALID`).

## Running Benchmarks

```bash
# Print runtime estimate for the full 10-launch hardened suite
./build/sensor_bench --estimate

# Quick smoke check (for verification only; never used in final reports)
taskset -c 3 ./build/sensor_bench --quick --mode all --out /tmp/smoke.csv

# Full 10-launch hardened runs (regime, tail, churn, branch, cold)
~/bench-venv/bin/python scripts/run_hardened_bench.py --mode regime --launches 10 --out-dir results_hardened
~/bench-venv/bin/python scripts/run_hardened_bench.py --mode tail   --launches 10 --out-dir results_hardened
~/bench-venv/bin/python scripts/run_hardened_bench.py --mode churn  --launches 10 --out-dir results_hardened
~/bench-venv/bin/python scripts/run_hardened_bench.py --mode branch --launches 10 --out-dir results_hardened
~/bench-venv/bin/python scripts/run_hardened_bench.py --mode cold   --launches 10 --out-dir results_hardened

# Hardware PMU counters (Zen 3)
./scripts/perf_counters.sh build/sensor_bench results_hardened

# Manual --legacy regression check against results_baseline/
~/bench-venv/bin/python scripts/verify_legacy_regression.py --out results_hardened/legacy_regression.csv
```

## Regenerating Figures from CSV

All plotting scripts read CSV files only (never hardcoded values):

```bash
~/bench-venv/bin/python scripts/plot_figures.py --dir results_hardened
~/bench-venv/bin/python scripts/plot_stress_figures.py --dir results_hardened
~/bench-venv/bin/python scripts/plot_regime_map.py --dir results_hardened
~/bench-venv/bin/python scripts/plot_branch_cache_regime.py --perf-csv results_hardened/perf_counters.csv
```

See [docs/METHODOLOGY.md](docs/METHODOLOGY.md) for fairness rules, traffic modes, EnTT pool pre-warming disclosure, and PMU event definitions.
