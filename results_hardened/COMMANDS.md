# Exact Commands Used for Phase 1 Hardened Measurements

Environment preconditions verified before every command:
- `scaling_governor=performance` (CPU 3 & CPU 9), `boost=1`, `smt_active=1`, `THP=always [madvise] never`, `kernel.perf_event_paranoid=1`
- `ROS_DISTRO` unset (plain CMake build)
- All benchmark runs pinned to logical CPU 3 (`taskset -c 3`) with SMT sibling CPU 9 monitored at `0.00%` busy (`mpstat -P 3,9`).

```bash
# 1. Build & correctness CTests (GCC 15.2.0)
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j6
ctest --test-dir build -L correctness --output-on-failure

# 2. Compiler sensitivity build & correctness CTests (Clang 21.1.8)
cmake -S . -B build-clang -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ \
  -DCMAKE_C_FLAGS="--gcc-install-dir=/usr/lib/gcc/x86_64-linux-gnu/15" \
  -DCMAKE_CXX_FLAGS="--gcc-install-dir=/usr/lib/gcc/x86_64-linux-gnu/15" \
  -DCMAKE_EXE_LINKER_FLAGS="--gcc-install-dir=/usr/lib/gcc/x86_64-linux-gnu/15"
cmake --build build-clang -j6
ctest --test-dir build-clang -L correctness --output-on-failure

# 3. Legacy regression check (3x interleaved against ~/baseline-build)
~/bench-venv/bin/python scripts/verify_legacy_regression.py --out results_hardened/legacy_regression.csv

# 4. 10-launch hardened sweeps
~/bench-venv/bin/python scripts/run_hardened_bench.py --mode branch --appendix-stress --launches 10 --core 3 --sibling 9 --out-dir results_hardened
~/bench-venv/bin/python scripts/run_hardened_bench.py --mode regime           --launches 10 --core 3 --sibling 9 --out-dir results_hardened
~/bench-venv/bin/python scripts/run_hardened_bench.py --mode tail             --launches 10 --core 3 --sibling 9 --out-dir results_hardened
~/bench-venv/bin/python scripts/run_hardened_bench.py --mode cold             --launches 10 --core 3 --sibling 9 --out-dir results_hardened
~/bench-venv/bin/python scripts/run_hardened_bench.py --mode churn            --launches 10 --core 3 --sibling 9 --out-dir results_hardened
~/bench-venv/bin/python scripts/run_hardened_bench.py --mode churn_low        --launches 10 --core 3 --sibling 9 --out-dir results_hardened
~/bench-venv/bin/python scripts/run_hardened_bench.py --mode bridge           --launches 10 --core 3 --sibling 9 --out-dir results_hardened
~/bench-venv/bin/python scripts/run_hardened_bench.py --mode headroom         --launches 10 --core 3 --sibling 9 --out-dir results_hardened
~/bench-venv/bin/python scripts/run_hardened_bench.py --mode hybrid_breakdown --launches 10 --core 3 --sibling 9 --out-dir results_hardened
~/bench-venv/bin/python scripts/run_hardened_bench.py --mode heap_bimodality  --launches 10 --core 3 --sibling 9 --out-dir results_hardened
~/bench-venv/bin/python scripts/run_hardened_bench.py --mode vehicle_scale    --launches 10 --core 3 --sibling 9 --out-dir results_hardened

# 5. In-process ROI PMU counters (perf_event_open around timed loop only, including N=2M appendix)
taskset -c 3 ./build/sensor_bench --mode pmu_roi --appendix-stress --out results_hardened/pmu_roi.csv

# 6. Regenerate figures strictly from CSV
~/bench-venv/bin/python scripts/plot_figures.py --dir results_hardened --out-dir .
~/bench-venv/bin/python scripts/plot_stress_figures.py --dir results_hardened --out-dir .
~/bench-venv/bin/python scripts/plot_regime_map.py --dir results_hardened --out-dir .
~/bench-venv/bin/python scripts/plot_branch_cache_regime.py --dir results_hardened --perf-csv results_hardened/pmu_roi.csv --out-dir .
```
