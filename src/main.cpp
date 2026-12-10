#include "SensorCommon.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <new>
#include <string>
#include <vector>

static std::atomic<uint64_t> g_alloc_count{0};

void* operator new(std::size_t size) {
    g_alloc_count.fetch_add(1, std::memory_order_relaxed);
    if (void* ptr = std::malloc(size)) return ptr;
    throw std::bad_alloc();
}

void operator delete(void* ptr) noexcept { std::free(ptr); }
void operator delete(void* ptr, std::size_t) noexcept { std::free(ptr); }

static volatile float    g_sink_f   = 0.0f;
static volatile uint64_t g_sink_u64 = 0;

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

    const uint64_t now_ns     = trace.empty() ? 2'000'000'000ULL : trace.back().timestamp_ns + 500'000ULL;
    const uint64_t timeout_ns = 1'000'000ULL;

    baseline.run_fusion_tick(now_ns, timeout_ns);
    candidate.run_fusion_tick(now_ns, timeout_ns);

    baseline.run_branch_heavy_tick(now_ns);
    candidate.run_branch_heavy_tick(now_ns);

    uint64_t base_chk = baseline.run_churn_tick(20, 7);
    uint64_t cand_chk = candidate.run_churn_tick(20, 7);
    if (base_chk != cand_chk) {
        std::cerr << "[FAIL] Churn checksum mismatch: " << base_chk << " vs " << cand_chk << "\n";
        return false;
    }

    for (uint32_t i = 0; i < num_sensors; ++i) {
        if (baseline.get_update_count(i) != candidate.get_update_count(i) ||
            baseline.get_status_flags(i) != candidate.get_status_flags(i) ||
            std::fabs(baseline.get_filtered_value(i) - candidate.get_filtered_value(i)) > 1e-6f ||
            std::fabs(baseline.get_fused_value(i) - candidate.get_fused_value(i)) > 1e-6f) {
            std::cerr << "[FAIL] State mismatch at sensor " << i << "\n";
            return false;
        }
    }
    return true;
}

struct BenchStats {
    double   p50_ns;
    double   p99_ns;
    double   jitter_ns;
    uint64_t steady_allocs;
};

template <typename Fn>
BenchStats measure_loop(Fn&& fn, int warmup_iters, int timed_iters) {
    for (int w = 0; w < warmup_iters; ++w) {
        fn();
    }

    std::vector<double> samples_ns;
    samples_ns.reserve(static_cast<std::size_t>(timed_iters));

    uint64_t allocs_before = g_alloc_count.load(std::memory_order_relaxed);
    for (int t = 0; t < timed_iters; ++t) {
        auto t0 = std::chrono::steady_clock::now();
        fn();
        auto t1 = std::chrono::steady_clock::now();
        samples_ns.push_back(static_cast<double>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count()
        ));
    }
    uint64_t allocs_after = g_alloc_count.load(std::memory_order_relaxed);

    std::sort(samples_ns.begin(), samples_ns.end());
    double p50 = samples_ns[samples_ns.size() / 2];
    std::size_t p99_idx = static_cast<std::size_t>(samples_ns.size() * 0.99);
    if (p99_idx >= samples_ns.size()) p99_idx = samples_ns.size() - 1;
    double p99 = samples_ns[p99_idx];

    return BenchStats{p50, p99, p99 - p50, allocs_after - allocs_before};
}

} // namespace

int main(int argc, char** argv) {
    // Mode 1: Single workload isolation for `perf stat`
    if (argc == 6 && std::string(argv[1]) == "--single") {
        std::string mode        = argv[2];
        std::string workload    = argv[3];
        uint32_t    num_sensors = static_cast<uint32_t>(std::stoul(argv[4]));
        uint32_t    num_frames  = static_cast<uint32_t>(std::stoul(argv[5]));

        auto trace = bench::generate_synthetic_can_trace(num_sensors, num_frames);
        std::unique_ptr<bench::ISensorPipeline> pipe;
        if (mode == "OOP_Polymorphic")       pipe = bench::make_oop_polymorphic_pipeline();
        else if (mode == "OOP_Encapsulated") pipe = bench::make_oop_encapsulated_pipeline();
        else if (mode == "OOP_HotColdSplit") pipe = bench::make_oop_hot_cold_pipeline();
        else                                 pipe = bench::make_ecs_entt_pipeline();

        pipe->init(num_sensors);
        const uint64_t now_ns     = trace.back().timestamp_ns + 500'000ULL;
        const uint64_t timeout_ns = 1'000'000ULL;

        BenchStats stats{};
        uint32_t tick = 0;
        if (workload == "ingest") {
            stats = measure_loop([&]() { pipe->process_batch(trace); }, 5, 50);
        } else if (workload == "fusion") {
            pipe->process_batch(trace);
            stats = measure_loop([&]() { pipe->run_fusion_tick(now_ns, timeout_ns); }, 50, 2000);
        } else if (workload == "branch") {
            pipe->process_batch(trace);
            stats = measure_loop([&]() { pipe->run_branch_heavy_tick(now_ns); }, 50, 1000);
        } else if (workload == "churn") {
            pipe->process_batch(trace);
            stats = measure_loop([&]() { g_sink_u64 = pipe->run_churn_tick(25, ++tick); }, 20, 400);
        } else {
            stats = measure_loop([&]() {
                pipe->process_batch(trace);
                pipe->run_fusion_tick(now_ns, timeout_ns);
            }, 5, 50);
        }

        g_sink_f = pipe->get_fused_value(num_sensors - 1);
        std::cout << mode << "," << workload << "," << num_sensors << "," << num_frames << ","
                  << stats.p50_ns << "," << stats.p99_ns << "," << stats.jitter_ns << ","
                  << stats.steady_allocs << "\n";
        return 0;
    }

    // Mode 2: Stress cases (`--stress`) -> component_churn & branch_heavy CSV
    if (argc == 2 && std::string(argv[1]) == "--stress") {
        std::cout << "pipeline,workload,param_val,num_sensors,p50_total_ns,p99_total_ns,jitter_ns,steady_allocs\n";

        const uint32_t num_frames = 20'000;

        // A. Component Churn Sweep (1% to 50% churn per tick at N=25,000 and N=250,000)
        const std::vector<uint32_t> churn_sensors = {25000, 250000};
        const std::vector<uint32_t> churn_rates   = {1, 5, 10, 25, 50};

        for (uint32_t n : churn_sensors) {
            auto trace = bench::generate_synthetic_can_trace(n, num_frames);
            auto p_poly  = bench::make_oop_polymorphic_pipeline();
            auto p_encap = bench::make_oop_encapsulated_pipeline();
            auto p_split = bench::make_oop_hot_cold_pipeline();
            auto p_ecs   = bench::make_ecs_entt_pipeline();

            if (!verify_equivalence(*p_encap, *p_poly, n, trace) ||
                !verify_equivalence(*p_encap, *p_split, n, trace) ||
                !verify_equivalence(*p_encap, *p_ecs, n, trace)) {
                std::cerr << "Equivalence failed at N=" << n << "\n";
                return 1;
            }

            for (uint32_t rate : churn_rates) {
                for (auto* p : {p_poly.get(), p_encap.get(), p_split.get(), p_ecs.get()}) {
                    p->init(n);
                    p->process_batch(trace);
                    uint32_t tick = 0;
                    auto stats = measure_loop([&]() { g_sink_u64 = p->run_churn_tick(rate, ++tick); }, 10, 200);
                    std::cout << p->name() << ",component_churn," << rate << "," << n << ","
                              << stats.p50_ns << "," << stats.p99_ns << ","
                              << stats.jitter_ns << "," << stats.steady_allocs << "\n";
                }
            }
        }

        // B. Branch-Heavy Anomaly Filtering Sweep across N
        const std::vector<uint32_t> branch_sensors = {1000, 10000, 50000, 100000, 250000};
        for (uint32_t n : branch_sensors) {
            auto trace = bench::generate_synthetic_can_trace(n, num_frames);
            const uint64_t now_ns = trace.back().timestamp_ns + 500'000ULL;

            auto p_poly  = bench::make_oop_polymorphic_pipeline();
            auto p_encap = bench::make_oop_encapsulated_pipeline();
            auto p_split = bench::make_oop_hot_cold_pipeline();
            auto p_ecs   = bench::make_ecs_entt_pipeline();

            for (auto* p : {p_poly.get(), p_encap.get(), p_split.get(), p_ecs.get()}) {
                p->init(n);
                p->process_batch(trace);
                auto stats = measure_loop([&]() { p->run_branch_heavy_tick(now_ns); }, 20, 400);
                g_sink_f = p->get_fused_value(n - 1);
                std::cout << p->name() << ",branch_heavy,0," << n << ","
                          << stats.p50_ns << "," << stats.p99_ns << ","
                          << stats.jitter_ns << "," << stats.steady_allocs << "\n";
            }
        }
        return 0;
    }

    // Mode 3: Default full crossover sweep
    const std::vector<uint32_t> sensor_counts = {
        10, 50, 100, 500, 1000, 2500, 5000, 10000, 25000, 50000, 100000, 250000
    };
    const uint32_t num_frames = 20'000;

    std::cout << "pipeline,workload,num_sensors,num_frames,p50_total_ns,p99_total_ns,jitter_ns,steady_allocs\n";

    for (uint32_t n : sensor_counts) {
        auto trace = bench::generate_synthetic_can_trace(n, num_frames);
        const uint64_t now_ns     = trace.back().timestamp_ns + 500'000ULL;
        const uint64_t timeout_ns = 1'000'000ULL;

        auto p_poly   = bench::make_oop_polymorphic_pipeline();
        auto p_encap  = bench::make_oop_encapsulated_pipeline();
        auto p_split  = bench::make_oop_hot_cold_pipeline();
        auto p_ecs    = bench::make_ecs_entt_pipeline();

        if (!verify_equivalence(*p_encap, *p_poly, n, trace) ||
            !verify_equivalence(*p_encap, *p_split, n, trace) ||
            !verify_equivalence(*p_encap, *p_ecs, n, trace)) {
            std::cerr << "Equivalence failed at N=" << n << "\n";
            return 1;
        }

        for (auto* p : {p_poly.get(), p_encap.get(), p_split.get(), p_ecs.get()}) {
            p->init(n);
            auto s_ingest = measure_loop([&]() { p->process_batch(trace); }, 5, 40);
            std::cout << p->name() << ",ingest_only," << n << "," << num_frames << ","
                      << s_ingest.p50_ns << "," << s_ingest.p99_ns << ","
                      << s_ingest.jitter_ns << "," << s_ingest.steady_allocs << "\n";

            p->init(n);
            p->process_batch(trace);
            auto s_fusion = measure_loop([&]() { p->run_fusion_tick(now_ns, timeout_ns); }, 50, 1000);
            g_sink_f = p->get_fused_value(n - 1);
            std::cout << p->name() << ",fusion_tick_only," << n << "," << num_frames << ","
                      << s_fusion.p50_ns << "," << s_fusion.p99_ns << ","
                      << s_fusion.jitter_ns << "," << s_fusion.steady_allocs << "\n";

            p->init(n);
            auto s_hybrid = measure_loop([&]() {
                p->process_batch(trace);
                p->run_fusion_tick(now_ns, timeout_ns);
            }, 5, 40);
            g_sink_f = p->get_fused_value(n - 1);
            std::cout << p->name() << ",hybrid_cycle," << n << "," << num_frames << ","
                      << s_hybrid.p50_ns << "," << s_hybrid.p99_ns << ","
                      << s_hybrid.jitter_ns << "," << s_hybrid.steady_allocs << "\n";
        }
    }

    return 0;
}
