#include "SensorCommon.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <new>
#include <numeric>
#include <string>
#include <vector>

// Global allocation counter for steady-state zero-allocation verification
static std::atomic<uint64_t> g_alloc_count{0};
static std::atomic<uint64_t> g_alloc_bytes{0};

void* operator new(std::size_t size) {
    g_alloc_count.fetch_add(1, std::memory_order_relaxed);
    g_alloc_bytes.fetch_add(size, std::memory_order_relaxed);
    if (void* ptr = std::malloc(size)) {
        return ptr;
    }
    throw std::bad_alloc();
}

void operator delete(void* ptr) noexcept {
    std::free(ptr);
}

void operator delete(void* ptr, std::size_t) noexcept {
    std::free(ptr);
}

namespace {

bool verify_equivalence(
    bench::ISensorPipeline& baseline,
    bench::ISensorPipeline& candidate,
    uint32_t num_sensors,
    const std::vector<bench::CanFrame>& trace
) {
    baseline.init(num_sensors);
    candidate.init(num_sensors);

    baseline.process_batch(trace);
    candidate.process_batch(trace);

    for (uint32_t i = 0; i < num_sensors; ++i) {
        uint32_t base_cnt = baseline.get_update_count(i);
        uint32_t cand_cnt = candidate.get_update_count(i);
        if (base_cnt != cand_cnt) {
            std::cerr << "[FAIL] Update count mismatch at sensor " << i
                      << ": " << base_cnt << " vs " << cand_cnt << "\n";
            return false;
        }

        float base_val = baseline.get_filtered_value(i);
        float cand_val = candidate.get_filtered_value(i);
        if (std::fabs(base_val - cand_val) > 1e-6f) {
            std::cerr << "[FAIL] Filtered value mismatch at sensor " << i
                      << ": " << base_val << " vs " << cand_val << "\n";
            return false;
        }
    }
    return true;
}

struct BenchStats {
    double   p50_ns_per_frame;
    double   p99_ns_per_frame;
    double   jitter_ns_per_frame; // p99 - p50
    uint64_t steady_state_allocs;
};

BenchStats run_timed_sweep(
    bench::ISensorPipeline& pipeline,
    uint32_t num_sensors,
    const std::vector<bench::CanFrame>& trace,
    int warmup_iters = 5,
    int timed_iters  = 40
) {
    pipeline.init(num_sensors);

    // Warmup runs to stabilize CPU frequency and branch predictors
    for (int w = 0; w < warmup_iters; ++w) {
        pipeline.process_batch(trace);
    }

    std::vector<double> per_frame_ns;
    per_frame_ns.reserve(static_cast<std::size_t>(timed_iters));

    uint64_t allocs_before = g_alloc_count.load(std::memory_order_relaxed);

    for (int t = 0; t < timed_iters; ++t) {
        auto t0 = std::chrono::steady_clock::now();
        pipeline.process_batch(trace);
        auto t1 = std::chrono::steady_clock::now();

        double batch_ns = static_cast<double>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count()
        );
        per_frame_ns.push_back(batch_ns / static_cast<double>(trace.size()));
    }

    uint64_t allocs_after = g_alloc_count.load(std::memory_order_relaxed);

    std::sort(per_frame_ns.begin(), per_frame_ns.end());
    double p50 = per_frame_ns[per_frame_ns.size() / 2];
    std::size_t p99_idx = static_cast<std::size_t>(per_frame_ns.size() * 0.99);
    if (p99_idx >= per_frame_ns.size()) p99_idx = per_frame_ns.size() - 1;
    double p99 = per_frame_ns[p99_idx];

    return BenchStats{
        p50,
        p99,
        p99 - p50,
        allocs_after - allocs_before
    };
}

} // namespace

int main(int argc, char** argv) {
    // Optional mode: run a single pipeline + sensor count for isolated `perf stat` profiling
    // Usage: ./sensor_bench --single <OOP_Contiguous|OOP_Polymorphic|ECS_EnTT> <num_sensors> <num_frames>
    if (argc == 5 && std::string(argv[1]) == "--single") {
        std::string mode        = argv[2];
        uint32_t    num_sensors = static_cast<uint32_t>(std::stoul(argv[3]));
        uint32_t    num_frames  = static_cast<uint32_t>(std::stoul(argv[4]));

        auto trace = bench::generate_synthetic_can_trace(num_sensors, num_frames);
        std::unique_ptr<bench::ISensorPipeline> pipe;
        if (mode == "OOP_Contiguous")       pipe = bench::make_oop_contiguous_pipeline();
        else if (mode == "OOP_Polymorphic") pipe = bench::make_oop_polymorphic_pipeline();
        else                                pipe = bench::make_ecs_entt_pipeline();

        auto stats = run_timed_sweep(*pipe, num_sensors, trace, 5, 50);
        std::cout << mode << "," << num_sensors << "," << num_frames << ","
                  << stats.p50_ns_per_frame << "," << stats.p99_ns_per_frame << ","
                  << stats.jitter_ns_per_frame << "," << stats.steady_state_allocs << "\n";
        return 0;
    }

    // Default full sweep across L1, L2, and LLC working-set regimes
    const std::vector<uint32_t> sensor_counts = {10, 50, 100, 500, 1000, 2500, 5000, 10000, 25000, 50000};
    const uint32_t num_frames = 100'000;

    std::cout << "pipeline,num_sensors,num_frames,p50_ns_per_frame,p99_ns_per_frame,jitter_ns,steady_allocs\n";

    for (uint32_t n : sensor_counts) {
        auto trace = bench::generate_synthetic_can_trace(n, num_frames);

        auto oop_contig = bench::make_oop_contiguous_pipeline();
        auto oop_poly   = bench::make_oop_polymorphic_pipeline();
        auto ecs_entt   = bench::make_ecs_entt_pipeline();

        // Gate: verify bit-exact output before collecting timing metrics
        if (!verify_equivalence(*oop_contig, *oop_poly, n, trace) ||
            !verify_equivalence(*oop_contig, *ecs_entt, n, trace)) {
            std::cerr << "Aborting due to equivalence failure at N=" << n << "\n";
            return 1;
        }

        for (auto* p : {oop_contig.get(), oop_poly.get(), ecs_entt.get()}) {
            auto stats = run_timed_sweep(*p, n, trace);
            std::cout << p->name() << "," << n << "," << num_frames << ","
                      << stats.p50_ns_per_frame << "," << stats.p99_ns_per_frame << ","
                      << stats.jitter_ns_per_frame << "," << stats.steady_state_allocs << "\n";
        }
    }

    return 0;
}
