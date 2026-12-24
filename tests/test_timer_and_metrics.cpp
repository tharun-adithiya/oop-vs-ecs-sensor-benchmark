#include "SensorCommon.hpp"
#include "bench/IFrameSource.hpp"
#include "bench/Metrics.hpp"
#include "bench/SignalTable.hpp"
#include "bench/SyntheticSource.hpp"

#include <chrono>
#include <iostream>
#include <vector>

int main() {
    // 1. Timer overhead calibration must be > 0 and reasonable (< 500 ns)
    const double overhead = bench::calibrate_timer_overhead_ns();
    if (overhead <= 0.0 || overhead > 500.0) {
        std::cerr << "Unexpected timer overhead: " << overhead << " ns\n";
        return 1;
    }

    // 2. Verify batched loops cannot be hoisted or eliminated by the compiler:
    // Measure K=1 vs K=100 fusion ticks on N=50 channels.
    const auto tbl = bench::SignalTable::make_synthetic(50, bench::IdMappingMode::Dense, 42);
    auto pipe = bench::make_oop_hot_cold_pipeline();
    pipe->init_with_table(tbl);
    std::vector<bench::CanFrame> prime;
    bench::build_priming_batch(tbl, prime);
    pipe->process_batch(prime);

    auto time_k = [&](uint32_t k) -> double {
        std::vector<double> samples;
        samples.reserve(200);
        for (uint32_t s = 0; s < 200; ++s) {
            const auto t0 = std::chrono::steady_clock::now();
            for (uint32_t i = 0; i < k; ++i) {
                pipe->run_fusion_tick(1'000'000ULL + s * 1000ULL + i, 500'000ULL);
                bench::clobber_memory();
            }
            const auto t1 = std::chrono::steady_clock::now();
            samples.push_back(static_cast<double>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count()
            ));
        }
        std::sort(samples.begin(), samples.end());
        return samples[samples.size() / 2];
    };

    const double t_k1   = time_k(1);
    const double t_k100 = time_k(100);
    const double ratio  = t_k100 / std::max(1.0, t_k1);
    // If hoisted, t_k100 would be ~t_k1 (ratio ~ 1). Expect >= 10x (typically ~40-100x).
    if (ratio < 10.0) {
        std::cerr << "Batched loop appears hoisted/eliminated: t_k1=" << t_k1
                  << " ns, t_k100=" << t_k100 << " ns (ratio=" << ratio << ")\n";
        return 1;
    }

    // 3. Verify measure_workload p99/p999 gating and batching flags
    bench::MeasureOptions opts_small{};
    opts_small.warmup_iters      = 10;
    opts_small.samples           = 200;
    opts_small.allow_batching    = true;
    opts_small.timer_overhead_ns = overhead;

    auto st_batched = bench::measure_workload(
        [](uint32_t) {},
        [&](uint32_t idx) { pipe->run_fusion_tick(1'000'000ULL + idx, 500'000ULL); },
        opts_small
    );
    if (!st_batched.batched || st_batched.batch_k < 2 || st_batched.valid_p99 || st_batched.valid_p999) {
        std::cerr << "Expected batched=true and valid_p99/valid_p999=false for tiny N=50 unbatched-disabled check\n";
        return 1;
    }

    bench::MeasureOptions opts_unbatched{};
    opts_unbatched.warmup_iters      = 10;
    opts_unbatched.samples           = 500; // < 10,000 -> p99 must be false
    opts_unbatched.allow_batching    = false;
    opts_unbatched.timer_overhead_ns = overhead;
    auto st_unbatched = bench::measure_workload(
        [](uint32_t) {},
        [&](uint32_t idx) { pipe->run_fusion_tick(1'000'000ULL + idx, 500'000ULL); },
        opts_unbatched
    );
    if (st_unbatched.batched || st_unbatched.valid_p99 || st_unbatched.valid_p999) {
        std::cerr << "Expected batched=false and valid_p99=false for samples=500\n";
        return 1;
    }

    // 4. Verify branch_fractions sums properly and exercises multiple branches
    bench::SyntheticSource src(tbl, false, 42);
    std::vector<bench::CanFrame> batch;
    batch.reserve(100);
    for (int t = 0; t < 5; ++t) {
        src.next_batch(batch, 50);
        pipe->process_batch(batch);
    }
    pipe->run_branch_heavy_tick(src.current_time_ns() + 500'000ULL);
    const auto bf = bench::compute_branch_fractions(*pipe, 50);
    if (bf.unprimed_frac != 0.0 || bf.high_frac <= 0.0 || bf.low_frac <= 0.0 || bf.mid_frac <= 0.0) {
        std::cerr << "Branch fractions check failed: unprimed=" << bf.unprimed_frac
                  << " high=" << bf.high_frac << " low=" << bf.low_frac << " mid=" << bf.mid_frac << "\n";
        return 1;
    }

    std::cout << "Timer & metrics checks passed (overhead=" << overhead
              << " ns, k1=" << t_k1 << " ns, k100=" << t_k100 << " ns, ratio=" << ratio << "x).\n";
    return 0;
}
