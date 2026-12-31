#include "SensorCommon.hpp"
#include "bench/IFrameSource.hpp"
#include "bench/Metrics.hpp"
#include "bench/PmuRoi.hpp"
#include "bench/ReplicatedTrace.hpp"
#include "bench/Sha256.hpp"
#include "bench/SignalTable.hpp"
#include "bench/SyntheticSource.hpp"
#include "bench/TraceReplay.hpp"
#include "bench/Verification.hpp"

#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <new>
#include <random>
#include <sstream>
#include <string>
#include <vector>

static std::atomic<uint64_t> g_alloc_count{0};

__attribute__((noinline))
void* operator new(std::size_t size) {
    g_alloc_count.fetch_add(1, std::memory_order_relaxed);
    if (void* ptr = std::malloc(size)) return ptr;
    throw std::bad_alloc();
}

__attribute__((noinline))
void operator delete(void* ptr) noexcept { std::free(ptr); }

__attribute__((noinline))
void operator delete(void* ptr, std::size_t) noexcept { std::free(ptr); }

static volatile float    g_sink_f   = 0.0f;
static volatile uint64_t g_sink_u64 = 0;

namespace {

uint64_t read_global_allocs() noexcept {
    return g_alloc_count.load(std::memory_order_relaxed);
}

struct CliConfig {
    std::string mode          = "all";     // all | regime | tail | churn | branch | cold | single | legacy | estimate
    bool        legacy        = false;
    bool        legacy_stress = false;
    bool        quick         = false;
    bool        cold_cache    = false;
    bool        appendix_2m   = false;
    bool        force_env     = false;
    std::string mapping_arg   = "dense";   // dense | sparse | both
    std::string traffic_arg   = "periodic"; // periodic | natural
    std::string pipelines_arg;
    std::string out_csv;
    std::string meta_out;
    uint32_t    run_id         = 1;
    uint64_t    order_seed     = 0;
    uint32_t    tail_samples   = 10'000;
    uint32_t    regime_samples = 1'000;
    double      headroom_pct   = 10.0;
    std::string heap_state     = "fresh";  // fresh | aged | both
    // --single args
    std::string single_pipe     = "OOP_Encapsulated";
    std::string single_workload = "branch";
    uint32_t    single_sensors  = 25'000;
    uint32_t    single_frames   = 20'000;
    std::string raw_cli;
    // --mode trace_replay
    std::string trace_path;
    std::string signals_path    = "config/signals_ego.yaml";
    uint32_t    frames_per_tick = 0;  // 0 = 10 ms windows of trace time
    uint32_t    warmup_passes   = 1;
    // --mode trace_scale
    uint32_t    replicas          = 1;
    std::string conditions_arg;   // shuffled,sorted_by_id,synthetic,single
    std::string single_trace_path = "traces/ego_run1.candump";
    uint64_t    start_window      = 0;
    uint64_t    warmup_windows    = 0;  // 0 = one pass (R <= 1000) or 1000
    uint32_t    scale_samples     = 0;  // 0 = tier default
};

std::vector<std::string> split_csv_arg(const std::string& s) {
    std::vector<std::string> out;
    std::stringstream ss(s);
    std::string item;
    while (std::getline(ss, item, ',')) {
        if (!item.empty()) out.push_back(item);
    }
    return out;
}

std::vector<std::string> default_main_pipelines() {
    return {"OOP_Polymorphic", "OOP_Encapsulated", "Manual_SoA_HotCold", "ECS_EnTT"};
}

std::vector<std::string> all_core_and_rawpages_pipelines() {
    return {"OOP_Polymorphic", "OOP_Encapsulated", "Manual_SoA_HotCold", "ECS_EnTT", "ECS_EnTT_RawPages"};
}

struct AgedHeapGuard {
    std::vector<std::unique_ptr<uint8_t[]>> anchors;

    explicit AgedHeapGuard(uint64_t seed = 0xA9E0FACE1234ULL) {
        // Deliberately scatter glibc ptmalloc pages/bins by allocating ~240k mixed
        // blocks (64 B..2048 B), retaining ~40k small anchors across pages while freeing ~200k.
        constexpr std::size_t kTotal = 240'000;
        std::vector<std::unique_ptr<uint8_t[]>> temp;
        temp.reserve(kTotal);
        anchors.reserve(kTotal / 5);
        uint64_t x = seed;
        auto next_u64 = [&]() -> uint64_t {
            x ^= x >> 12;
            x ^= x << 25;
            x ^= x >> 27;
            return x * 0x2545F4914F6CDD1DULL;
        };
        for (std::size_t i = 0; i < kTotal; ++i) {
            const uint64_t r = next_u64();
            const std::size_t sz = (i % 6u == 0u) ? 32u : (64u + static_cast<std::size_t>(r % 1920u));
            auto ptr = std::make_unique<uint8_t[]>(sz);
            ptr[0] = static_cast<uint8_t>(r & 0xFFu);
            if ((i % 6u) == 0u) {
                anchors.push_back(std::move(ptr));
            } else {
                temp.push_back(std::move(ptr));
                if (temp.size() > 8000u && (r & 3u) == 0u) {
                    const std::size_t drop_idx = static_cast<std::size_t>(next_u64() % temp.size());
                    temp[drop_idx].reset();
                }
            }
        }
        temp.clear();
    }
};

bench::BenchStats summarize_raw_samples(
    std::vector<double>& samples_ns,
    uint64_t steady_allocs,
    const struct rusage& ru_before,
    const struct rusage& ru_after
) {
    bench::BenchStats st{};
    st.samples = static_cast<uint32_t>(samples_ns.size());
    st.batched = false;
    st.batch_k = 1u;
    st.steady_allocs = steady_allocs;
    st.nivcsw = ru_after.ru_nivcsw - ru_before.ru_nivcsw;
    st.nvcsw  = ru_after.ru_nvcsw - ru_before.ru_nvcsw;
    st.majflt = ru_after.ru_majflt - ru_before.ru_majflt;
    st.minflt = ru_after.ru_minflt - ru_before.ru_minflt;
    st.noisy_flag = (st.majflt > 0) || (st.nivcsw > static_cast<long>(std::max<uint32_t>(5u, st.samples / 100u)));
    if (samples_ns.empty()) return st;
    std::sort(samples_ns.begin(), samples_ns.end());
    auto pct = [&](double q) -> double {
        std::size_t idx = static_cast<std::size_t>(q * static_cast<double>(samples_ns.size()));
        if (idx >= samples_ns.size()) idx = samples_ns.size() - 1;
        return samples_ns[idx];
    };
    st.p50_ns = pct(0.50);
    st.iqr_ns = pct(0.75) - pct(0.25);
    st.valid_p99  = (st.samples >= 10'000u);
    st.valid_p999 = (st.samples >= 100'000u);
    if (st.valid_p99) {
        st.p99_ns    = pct(0.99);
        st.jitter_ns = st.p99_ns - st.p50_ns;
    }
    if (st.valid_p999) {
        st.p999_ns = pct(0.999);
    }
    return st;
}

std::vector<std::string> all_churn_pipelines() {
    return {
        "OOP_Polymorphic",
        "OOP_Encapsulated",
        "Manual_SoA_HotCold",
        "Manual_SoA_IndexList",
        "Manual_SoA_Bitset",
        "ECS_EnTT",
        "ECS_EnTT_FlagOnly",
        "ECS_EnTT_OwningGroup"
    };
}

void maybe_shuffle_pipelines(std::vector<std::string>& names, uint64_t seed) {
    if (seed == 0 || names.size() <= 1) return;
    std::mt19937_64 rng(seed);
    std::shuffle(names.begin(), names.end(), rng);
}

// -----------------------------------------------------------------------------
// Legacy Mode (Item 0 regression compatibility)
// -----------------------------------------------------------------------------
struct LegacyStats {
    double   p50_ns;
    double   p99_ns;
    double   jitter_ns;
    uint64_t steady_allocs;
};

template <typename Fn>
LegacyStats measure_legacy_loop(Fn&& fn, int warmup_iters, int timed_iters) {
    for (int w = 0; w < warmup_iters; ++w) {
        fn();
    }
    std::vector<double> samples_ns;
    samples_ns.reserve(static_cast<std::size_t>(timed_iters));

    const uint64_t allocs_before = read_global_allocs();
    for (int t = 0; t < timed_iters; ++t) {
        const auto t0 = std::chrono::steady_clock::now();
        fn();
        const auto t1 = std::chrono::steady_clock::now();
        samples_ns.push_back(static_cast<double>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count()
        ));
    }
    const uint64_t allocs_after = read_global_allocs();

    std::sort(samples_ns.begin(), samples_ns.end());
    const double p50 = samples_ns[samples_ns.size() / 2];
    std::size_t p99_idx = static_cast<std::size_t>(samples_ns.size() * 0.99);
    if (p99_idx >= samples_ns.size()) p99_idx = samples_ns.size() - 1;
    const double p99 = samples_ns[p99_idx];
    return LegacyStats{p50, p99, p99 - p50, allocs_after - allocs_before};
}

int run_legacy_mode(const CliConfig& cfg, std::ostream& out) {
    if (cfg.mode == "single") {
        const auto trace = bench::generate_synthetic_can_trace(cfg.single_sensors, cfg.single_frames);
        auto pipe = bench::make_pipeline_by_name(cfg.single_pipe);
        pipe->init(cfg.single_sensors);
        const uint64_t now_ns     = trace.back().timestamp_ns + 500'000ULL;
        const uint64_t timeout_ns = 1'000'000ULL;

        LegacyStats stats{};
        uint32_t tick = 0;
        if (cfg.single_workload == "ingest") {
            stats = measure_legacy_loop([&]() { pipe->process_batch(trace); }, 5, 50);
        } else if (cfg.single_workload == "fusion") {
            pipe->process_batch(trace);
            stats = measure_legacy_loop([&]() { pipe->run_fusion_tick(now_ns, timeout_ns); }, 50, 2000);
        } else if (cfg.single_workload == "branch") {
            pipe->process_batch(trace);
            stats = measure_legacy_loop([&]() { pipe->run_branch_heavy_tick(now_ns); }, 50, 1000);
        } else if (cfg.single_workload == "churn") {
            pipe->process_batch(trace);
            stats = measure_legacy_loop([&]() { g_sink_u64 = pipe->run_churn_tick(25, ++tick); }, 20, 400);
        } else {
            stats = measure_legacy_loop([&]() {
                pipe->process_batch(trace);
                pipe->run_fusion_tick(now_ns, timeout_ns);
            }, 5, 50);
        }
        g_sink_f = pipe->get_fused_value(cfg.single_sensors - 1);
        out << pipe->legacy_name() << "," << cfg.single_workload << "," << cfg.single_sensors << ","
            << cfg.single_frames << "," << stats.p50_ns << "," << stats.p99_ns << ","
            << stats.jitter_ns << "," << stats.steady_allocs << "\n";
        return 0;
    }

    if (cfg.legacy_stress) {
        out << "pipeline,workload,param_val,num_sensors,p50_total_ns,p99_total_ns,jitter_ns,steady_allocs\n";
        const uint32_t num_frames = 20'000;
        const std::vector<uint32_t> churn_sensors = {25000, 250000};
        const std::vector<uint32_t> churn_rates   = {1, 5, 10, 25, 50};

        for (uint32_t n : churn_sensors) {
            const auto trace = bench::generate_synthetic_can_trace(n, num_frames);
            auto p_poly  = bench::make_oop_polymorphic_pipeline();
            auto p_encap = bench::make_oop_encapsulated_pipeline();
            auto p_split = bench::make_oop_hot_cold_pipeline();
            auto p_ecs   = bench::make_ecs_entt_pipeline();

            if (!bench::verify_equivalence(*p_encap, *p_poly, n, trace) ||
                !bench::verify_equivalence(*p_encap, *p_split, n, trace) ||
                !bench::verify_equivalence(*p_encap, *p_ecs, n, trace)) {
                std::cerr << "Equivalence failed at N=" << n << "\n";
                return 1;
            }
            for (uint32_t rate : churn_rates) {
                for (auto* p : {p_poly.get(), p_encap.get(), p_split.get(), p_ecs.get()}) {
                    p->init(n);
                    p->process_batch(trace);
                    uint32_t tick = 0;
                    const auto stats = measure_legacy_loop([&]() { g_sink_u64 = p->run_churn_tick(rate, ++tick); }, 10, 200);
                    out << p->legacy_name() << ",component_churn," << rate << "," << n << ","
                        << stats.p50_ns << "," << stats.p99_ns << ","
                        << stats.jitter_ns << "," << stats.steady_allocs << "\n";
                }
            }
        }

        const std::vector<uint32_t> branch_sensors = {1000, 10000, 50000, 100000, 250000};
        for (uint32_t n : branch_sensors) {
            const auto trace = bench::generate_synthetic_can_trace(n, num_frames);
            const uint64_t now_ns = trace.back().timestamp_ns + 500'000ULL;

            auto p_poly  = bench::make_oop_polymorphic_pipeline();
            auto p_encap = bench::make_oop_encapsulated_pipeline();
            auto p_split = bench::make_oop_hot_cold_pipeline();
            auto p_ecs   = bench::make_ecs_entt_pipeline();

            for (auto* p : {p_poly.get(), p_encap.get(), p_split.get(), p_ecs.get()}) {
                p->init(n);
                p->process_batch(trace);
                const auto stats = measure_legacy_loop([&]() { p->run_branch_heavy_tick(now_ns); }, 20, 400);
                g_sink_f = p->get_fused_value(n - 1);
                out << p->legacy_name() << ",branch_heavy,0," << n << ","
                    << stats.p50_ns << "," << stats.p99_ns << ","
                    << stats.jitter_ns << "," << stats.steady_allocs << "\n";
            }
        }
        return 0;
    }

    const std::vector<uint32_t> sensor_counts = {
        10, 50, 100, 500, 1000, 2500, 5000, 10000, 25000, 50000, 100000, 250000
    };
    const uint32_t num_frames = 20'000;
    out << "pipeline,workload,num_sensors,num_frames,p50_total_ns,p99_total_ns,jitter_ns,steady_allocs\n";

    for (uint32_t n : sensor_counts) {
        const auto trace = bench::generate_synthetic_can_trace(n, num_frames);
        const uint64_t now_ns     = trace.back().timestamp_ns + 500'000ULL;
        const uint64_t timeout_ns = 1'000'000ULL;

        auto p_poly  = bench::make_oop_polymorphic_pipeline();
        auto p_encap = bench::make_oop_encapsulated_pipeline();
        auto p_split = bench::make_oop_hot_cold_pipeline();
        auto p_ecs   = bench::make_ecs_entt_pipeline();

        if (!bench::verify_equivalence(*p_encap, *p_poly, n, trace) ||
            !bench::verify_equivalence(*p_encap, *p_split, n, trace) ||
            !bench::verify_equivalence(*p_encap, *p_ecs, n, trace)) {
            std::cerr << "Equivalence failed at N=" << n << "\n";
            return 1;
        }

        for (auto* p : {p_poly.get(), p_encap.get(), p_split.get(), p_ecs.get()}) {
            p->init(n);
            const auto s_ingest = measure_legacy_loop([&]() { p->process_batch(trace); }, 5, 40);
            out << p->legacy_name() << ",ingest_only," << n << "," << num_frames << ","
                << s_ingest.p50_ns << "," << s_ingest.p99_ns << ","
                << s_ingest.jitter_ns << "," << s_ingest.steady_allocs << "\n";

            p->init(n);
            p->process_batch(trace);
            const auto s_fusion = measure_legacy_loop([&]() { p->run_fusion_tick(now_ns, timeout_ns); }, 50, 1000);
            g_sink_f = p->get_fused_value(n - 1);
            out << p->legacy_name() << ",fusion_tick_only," << n << "," << num_frames << ","
                << s_fusion.p50_ns << "," << s_fusion.p99_ns << ","
                << s_fusion.jitter_ns << "," << s_fusion.steady_allocs << "\n";

            p->init(n);
            const auto s_hybrid = measure_legacy_loop([&]() {
                p->process_batch(trace);
                p->run_fusion_tick(now_ns, timeout_ns);
            }, 5, 40);
            g_sink_f = p->get_fused_value(n - 1);
            out << p->legacy_name() << ",hybrid_cycle," << n << "," << num_frames << ","
                << s_hybrid.p50_ns << "," << s_hybrid.p99_ns << ","
                << s_hybrid.jitter_ns << "," << s_hybrid.steady_allocs << "\n";
        }
    }
    return 0;
}

// -----------------------------------------------------------------------------
// Hardened Benchmark Helpers
// -----------------------------------------------------------------------------
constexpr const char* kHardenedHeader =
    "run_id,env_valid,pipeline,display_name,workload,stage,mapping_mode,traffic_mode,"
    "num_sensors,frames_per_tick,implied_channel_hz,active_fraction,"
    "density_pct,churn_pct,samples,batched,batch_k,cold_cache,"
    "p50_ns,iqr_ns,p99_ns,p999_ns,jitter_ns,steady_allocs,nivcsw,majflt,noisy_flag,checksum\n";

void write_csv_row(
    std::ostream& out,
    uint32_t run_id,
    bool env_valid,
    const std::string& pipeline,
    const std::string& display_name,
    const std::string& workload,
    const std::string& stage,
    bench::IdMappingMode mapping,
    const std::string& traffic_mode,
    uint32_t num_sensors,
    uint32_t frames_per_tick,
    double active_fraction,
    uint32_t density_pct,
    uint32_t churn_pct,
    bool cold_cache,
    const bench::BenchStats& st,
    uint64_t checksum
) {
    const double implied_hz = bench::SyntheticSource::implied_channel_hz(frames_per_tick, num_sensors);
    out << run_id << ","
        << (env_valid ? "VALID" : "INVALID") << ","
        << pipeline << ","
        << display_name << ","
        << workload << ","
        << stage << ","
        << bench::to_string(mapping) << ","
        << traffic_mode << ","
        << num_sensors << ","
        << frames_per_tick << ","
        << std::fixed << std::setprecision(4) << implied_hz << ","
        << std::setprecision(4) << active_fraction << ","
        << density_pct << ","
        << churn_pct << ","
        << st.samples << ","
        << (st.batched ? 1 : 0) << ","
        << st.batch_k << ","
        << (cold_cache ? 1 : 0) << ","
        << std::setprecision(2) << st.p50_ns << ","
        << std::setprecision(2) << st.iqr_ns << ",";

    if (st.valid_p99) out << std::setprecision(2) << st.p99_ns << ",";
    else out << "NA,";

    if (st.valid_p999) out << std::setprecision(2) << st.p999_ns << ",";
    else out << "NA,";

    if (st.valid_p99) out << std::setprecision(2) << st.jitter_ns << ",";
    else out << "NA,";

    out << st.steady_allocs << ","
        << st.nivcsw << ","
        << st.majflt << ","
        << (st.noisy_flag ? 1 : 0) << ","
        << checksum << "\n";
}

double compute_active_fraction(const bench::ISensorPipeline& pipe, uint32_t n) {
    if (n == 0) return 0.0;
    uint32_t active = 0;
    for (uint32_t i = 0; i < n; ++i) {
        if (pipe.get_update_count(i) > 0u) ++active;
    }
    return static_cast<double>(active) / static_cast<double>(n);
}

struct RotatingBatches {
    std::vector<bench::CanFrame>              prime;
    std::vector<std::vector<bench::CanFrame>> ticks;
    std::vector<std::vector<bench::CanFrame>> pre_ticks;
    uint64_t                                  last_ts_ns = 1'000'000'000ULL;
};

RotatingBatches build_rotating_batches(
    const bench::SignalTable& table,
    uint32_t frames_per_tick,
    uint32_t num_batches = 16,
    uint64_t seed = 42ULL
) {
    RotatingBatches rb;
    bench::build_priming_batch(table, rb.prime, 900'000'000ULL, seed);
    bench::SyntheticSource src(table, false, seed, 10'000'000ULL);
    rb.ticks.resize(num_batches);
    rb.pre_ticks.resize(num_batches);
    const uint32_t pre_f = std::min<uint32_t>(frames_per_tick, 2000u);
    for (uint32_t b = 0; b < num_batches; ++b) {
        rb.ticks[b].reserve(frames_per_tick);
        src.next_batch(rb.ticks[b], frames_per_tick);
        rb.pre_ticks[b].assign(rb.ticks[b].begin(), rb.ticks[b].begin() + pre_f);
    }
    rb.last_ts_ns = src.current_time_ns();
    return rb;
}

uint64_t run_lookup_only_batch(const std::vector<bench::CanFrame>& frames, const bench::SignalTable& table) noexcept {
    uint64_t acc = 0;
    uint32_t idx = 0;
    float val = 0.0f;
    uint8_t flags = 0;
    for (const auto& f : frames) {
        if (bench::decode_can_frame_fast(f, table, idx, val, flags)) {
            uint32_t vbits = 0;
            std::memcpy(&vbits, &val, sizeof(uint32_t));
            acc += static_cast<uint64_t>(idx ^ flags ^ (vbits & 0xFFu));
        }
    }
    return acc;
}

struct RunContext {
    double                                                timer_overhead_ns = 20.0;
    bool                                                  env_valid = true;
    std::unique_ptr<bench::ColdCacheFlusher>              flusher;
    std::vector<bench::PipelineFootprint>                 footprints;
    std::vector<std::pair<std::string, bench::BranchFractions>> branch_summaries;
    bench::AccessFreqStats                                access_stats{};
    bool                                                  has_access_stats = false;
    uint32_t                                              last_signal_table_bytes = 0;
    std::vector<std::string>                              recorded_pipeline_order;
};

void record_footprint_once(RunContext& ctx, const bench::ISensorPipeline& pipe) {
    for (const auto& fp : ctx.footprints) {
        if (fp.name == pipe.name() && fp.working_set_bytes == pipe.working_set_bytes()) {
            return;
        }
    }
    ctx.footprints.push_back(bench::PipelineFootprint{
        pipe.name(),
        pipe.display_name(),
        pipe.bytes_per_entity(),
        pipe.working_set_bytes(),
        pipe.hot_working_set_bytes()
    });
}

uint32_t resolve_frames_for_mode(const bench::SignalTable& table, uint32_t requested_f, const std::string& traffic_mode) {
    if (traffic_mode == "natural") {
        return bench::SyntheticSource::natural_frames_per_tick(table);
    }
    return requested_f;
}

int run_lookup_and_pipelines_for_cell(
    const CliConfig& cfg,
    RunContext& ctx,
    std::ostream& out,
    const bench::SignalTable& table,
    uint32_t frames_per_tick,
    const std::string& traffic_mode,
    const std::vector<std::string>& workloads,
    const std::vector<std::string>& pipeline_names,
    uint32_t samples,
    bool allow_batching,
    bool cold_cache
) {
    const uint32_t n = table.size();
    const uint32_t actual_f = resolve_frames_for_mode(table, frames_per_tick, traffic_mode);
    const auto rb = build_rotating_batches(table, actual_f, 16u, 42ULL + cfg.run_id);
    const uint32_t ring = static_cast<uint32_t>(rb.ticks.size());
    constexpr uint64_t kTimeoutNs = 1'000'000ULL;

    ctx.last_signal_table_bytes = static_cast<uint32_t>(table.lookup_table_bytes());

    auto make_opts = [&](uint32_t warmup) {
        bench::MeasureOptions opts{};
        opts.warmup_iters      = warmup;
        opts.samples           = samples;
        opts.allow_batching    = allow_batching;
        opts.timer_overhead_ns = ctx.timer_overhead_ns;
        opts.flusher           = cold_cache ? ctx.flusher.get() : nullptr;
        opts.read_allocs       = &read_global_allocs;
        return opts;
    };

    // Measure shared decode + SignalTable lookup stage once per (N, F, mapping)
    bool want_ingest = std::find(workloads.begin(), workloads.end(), "ingest_only") != workloads.end();
    if (want_ingest) {
        const uint32_t lookup_warmup = std::min<uint32_t>(20u, samples / 10u + 1u);
        const auto st_lookup = bench::measure_workload(
            [](uint32_t) {},
            [&](uint32_t iter) {
                const uint64_t acc = run_lookup_only_batch(rb.ticks[iter % ring], table);
                bench::do_not_optimize(acc);
                g_sink_u64 = acc;
            },
            make_opts(lookup_warmup)
        );
        write_csv_row(
            out, cfg.run_id, ctx.env_valid, "Lookup_Only", "Shared Decode + SignalTable Lookup",
            "lookup_only", "decode_lookup", table.mode(), traffic_mode,
            n, actual_f, 1.0, 0, 0, cold_cache, st_lookup, g_sink_u64
        );
    }

    std::vector<std::string> ordered = pipeline_names;
    maybe_shuffle_pipelines(ordered, cfg.order_seed ? (cfg.order_seed + n + actual_f) : 0ULL);
    if (ctx.recorded_pipeline_order.empty()) {
        ctx.recorded_pipeline_order = ordered;
    }

    for (const auto& pname : ordered) {
        auto pipe = bench::make_pipeline_by_name(pname);

        for (const auto& wl : workloads) {
            pipe->init_with_table(table);
            // Amendment 5: universal priming of 100% of channels before ALL timed runs
            pipe->process_batch(rb.prime);
            const double active_frac = compute_active_fraction(*pipe, n);
            const uint32_t ingest_warmup = std::min<uint32_t>(20u, samples / 10u + 1u);

            if (wl == "ingest_only") {
                const auto st = bench::measure_workload(
                    [](uint32_t) {},
                    [&](uint32_t iter) { pipe->process_batch(rb.ticks[iter % ring]); },
                    make_opts(ingest_warmup)
                );
                g_sink_f = pipe->get_filtered_value(n - 1);
                write_csv_row(
                    out, cfg.run_id, ctx.env_valid, pipe->name(), pipe->display_name(),
                    "ingest_only", "ingest_total", table.mode(), traffic_mode,
                    n, actual_f, active_frac, 0, 0, cold_cache, st, 0
                );
            } else if (wl == "fusion_tick_only") {
                uint64_t sim_now = rb.prime.back().timestamp_ns;
                const auto st = bench::measure_workload(
                    [&](uint32_t iter) {
                        const auto& b = rb.pre_ticks[iter % ring];
                        pipe->process_batch(b);
                        sim_now = b.empty() ? (sim_now + 10'000'000ULL) : (b.back().timestamp_ns + 500'000ULL);
                    },
                    [&](uint32_t) { pipe->run_fusion_tick(sim_now, kTimeoutNs); },
                    make_opts(std::min<uint32_t>(30u, samples / 10u + 1u))
                );
                g_sink_f = pipe->get_fused_value(n - 1);
                write_csv_row(
                    out, cfg.run_id, ctx.env_valid, pipe->name(), pipe->display_name(),
                    "fusion_tick_only", "fusion", table.mode(), traffic_mode,
                    n, actual_f, active_frac, 0, 0, cold_cache, st, 0
                );
            } else if (wl == "hybrid_cycle") {
                const auto st = bench::measure_workload(
                    [](uint32_t) {},
                    [&](uint32_t iter) {
                        const auto& b = rb.ticks[iter % ring];
                        pipe->process_batch(b);
                        const uint64_t now_ns = b.empty() ? 2'000'000'000ULL : (b.back().timestamp_ns + 500'000ULL);
                        pipe->run_fusion_tick(now_ns, kTimeoutNs);
                    },
                    make_opts(ingest_warmup)
                );
                g_sink_f = pipe->get_fused_value(n - 1);
                write_csv_row(
                    out, cfg.run_id, ctx.env_valid, pipe->name(), pipe->display_name(),
                    "hybrid_cycle", "ingest+fusion", table.mode(), traffic_mode,
                    n, actual_f, active_frac, 0, 0, cold_cache, st, 0
                );
            } else if (wl == "branch_heavy") {
                uint64_t sim_now = rb.prime.back().timestamp_ns;
                const auto st = bench::measure_workload(
                    [&](uint32_t iter) {
                        const auto& b = rb.pre_ticks[iter % ring];
                        pipe->process_batch(b);
                        sim_now = b.empty() ? (sim_now + 10'000'000ULL) : (b.back().timestamp_ns + 500'000ULL);
                    },
                    [&](uint32_t) { pipe->run_branch_heavy_tick(sim_now); },
                    make_opts(std::min<uint32_t>(30u, samples / 10u + 1u))
                );
                g_sink_f = pipe->get_fused_value(n - 1);
                if (pname == ordered.front()) {
                    const auto bf = bench::compute_branch_fractions(*pipe, n);
                    ctx.branch_summaries.emplace_back(
                        "N=" + std::to_string(n) + "_F=" + std::to_string(actual_f) + "_" + bench::to_string(table.mode()),
                        bf
                    );
                }
                write_csv_row(
                    out, cfg.run_id, ctx.env_valid, pipe->name(), pipe->display_name(),
                    "branch_heavy", "branch_filter", table.mode(), traffic_mode,
                    n, actual_f, active_frac, 0, 0, cold_cache, st, 0
                );
            }

            if (pname == ordered.back() && wl == "ingest_only" && n == 10'000u &&
                traffic_mode == "natural" && !ctx.has_access_stats) {
                // Capture periodic access-frequency distribution over (warmup + samples) ticks
                ctx.access_stats = bench::compute_access_freq_stats(
                    *pipe, table, static_cast<double>(ingest_warmup + samples) * 0.01
                );
                ctx.has_access_stats = true;
            }
            record_footprint_once(ctx, *pipe);
        }
    }
    return 0;
}

int run_churn_matrix(
    const CliConfig& cfg,
    RunContext& ctx,
    std::ostream& out,
    const std::vector<uint32_t>& ns,
    const std::vector<uint32_t>& densities,
    const std::vector<uint32_t>& churn_rates,
    uint32_t samples
) {
    const std::vector<std::string> variants =
        cfg.pipelines_arg.empty() ? all_churn_pipelines() : split_csv_arg(cfg.pipelines_arg);

    for (uint32_t n : ns) {
        const auto table = bench::SignalTable::make_synthetic(n, bench::IdMappingMode::Dense, 42ULL);
        const uint32_t f = bench::SyntheticSource::natural_frames_per_tick(table);
        const auto rb = build_rotating_batches(table, std::min<uint32_t>(n, 5000u), 4u, 42ULL);

        std::vector<std::string> ordered = variants;
        maybe_shuffle_pipelines(ordered, cfg.order_seed ? (cfg.order_seed + n) : 0ULL);

        for (uint32_t d : densities) {
            for (uint32_t c : churn_rates) {
                uint64_t expected_chk = 0;
                uint64_t expected_consume_chk = 0;
                bool have_expected = false;

                for (const auto& pname : ordered) {
                    auto pipe = bench::make_pipeline_by_name(pname);
                    pipe->init_with_table(table);
                    pipe->process_batch(rb.prime);
                    pipe->process_batch(rb.ticks[0]); // vary per-channel update_count before churn
                    const double active_frac = compute_active_fraction(*pipe, n);
                    pipe->init_churn_state(d, 42ULL);

                    // Verify identical initial & post-toggle checksums across variants
                    pipe->churn_toggle_phase(c);
                    const uint64_t chk = pipe->churn_consume_phase();
                    if (!have_expected) {
                        expected_chk = chk;
                    } else if (chk != expected_chk) {
                        std::cerr << "[FAIL] Churn checksum mismatch in " << pname
                                  << " (N=" << n << ", D=" << d << ", C=" << c << "): "
                                  << chk << " != " << expected_chk << "\n";
                        return 1;
                    }

                    // Re-init cleanly before timing toggle & consume separately.
                    // Note: do NOT call process_batch after init_churn_state, because compute_sensor_step
                    // overwrites status_flags (clearing bit 0x40 used by FlagOnly variants).
                    pipe->init_with_table(table);
                    pipe->process_batch(rb.prime);
                    pipe->process_batch(rb.ticks[0]);
                    pipe->init_churn_state(d, 42ULL);

                    bench::MeasureOptions opts{};
                    opts.warmup_iters      = std::min<uint32_t>(20u, samples / 10u + 1u);
                    opts.samples           = samples;
                    opts.allow_batching    = false;
                    opts.timer_overhead_ns = ctx.timer_overhead_ns;
                    opts.flusher           = cfg.cold_cache ? ctx.flusher.get() : nullptr;
                    opts.read_allocs       = &read_global_allocs;

                    const auto st_toggle = bench::measure_workload(
                        [](uint32_t) {},
                        [&](uint32_t) { pipe->churn_toggle_phase(c); },
                        opts
                    );
                    const uint64_t toggle_chk = pipe->churn_consume_phase();
                    write_csv_row(
                        out, cfg.run_id, ctx.env_valid, pipe->name(), pipe->display_name(),
                        "churn_toggle", "toggle", table.mode(), "natural",
                        n, f, active_frac, d, c, cfg.cold_cache, st_toggle, toggle_chk
                    );

                    // Time consume phase separately (untimed toggle keeps alerted subset rotating)
                    pipe->init_with_table(table);
                    pipe->process_batch(rb.prime);
                    pipe->process_batch(rb.ticks[0]);
                    pipe->init_churn_state(d, 42ULL);

                    const auto st_consume = bench::measure_workload(
                        [&](uint32_t) { pipe->churn_toggle_phase(c); },
                        [&](uint32_t) {
                            const uint64_t sum = pipe->churn_consume_phase();
                            bench::do_not_optimize(sum);
                            g_sink_u64 = sum;
                        },
                        opts
                    );
                    if (!have_expected) {
                        expected_consume_chk = g_sink_u64;
                        have_expected = true;
                    } else if (g_sink_u64 != expected_consume_chk) {
                        std::cerr << "[FAIL] Churn consume final checksum mismatch in " << pname
                                  << " (N=" << n << ", D=" << d << ", C=" << c << "): "
                                  << g_sink_u64 << " != " << expected_consume_chk << "\n";
                        return 1;
                    }
                    write_csv_row(
                        out, cfg.run_id, ctx.env_valid, pipe->name(), pipe->display_name(),
                        "churn_consume", "consume", table.mode(), "natural",
                        n, f, active_frac, d, c, cfg.cold_cache, st_consume, g_sink_u64
                    );

                    record_footprint_once(ctx, *pipe);
                }
            }
        }
    }
    return 0;
}

template <typename PreFn, typename WorkFn>
bench::PmuRoiCounts measure_pmu_roi(
    PreFn&& pre_fn,
    WorkFn&& work_fn,
    uint32_t warmup_iters,
    uint32_t samples,
    bool has_pre_work,
    bench::ColdCacheFlusher* flusher,
    double& out_p50_ns
) {
    bench::PmuRoiCounts counts{};
    bench::PmuRoiSession pass_a(0);
    bench::PmuRoiSession pass_b(1);
    if (!pass_a.valid() || !pass_b.valid()) {
        return counts;
    }
    counts.supported = true;

    for (uint32_t w = 0; w < warmup_iters; ++w) {
        pre_fn(w);
        work_fn(w);
        bench::clobber_memory();
    }

    std::vector<double> samples_ns;
    samples_ns.reserve(samples);

    // Pass A: cycles, instructions, L1d-load-misses, L2-demand-DC-misses (zero multiplexing)
    pass_a.reset();
    uint32_t iter = warmup_iters;
    if (!has_pre_work && !flusher) {
        pass_a.enable();
        for (uint32_t s = 0; s < samples; ++s) {
            const auto t0 = std::chrono::steady_clock::now();
            work_fn(iter++);
            bench::clobber_memory();
            const auto t1 = std::chrono::steady_clock::now();
            samples_ns.push_back(static_cast<double>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count()
            ));
        }
        pass_a.disable();
    } else {
        for (uint32_t s = 0; s < samples; ++s) {
            pre_fn(iter);
            if (flusher) bench::do_not_optimize(flusher->flush());
            pass_a.enable();
            const auto t0 = std::chrono::steady_clock::now();
            work_fn(iter++);
            bench::clobber_memory();
            const auto t1 = std::chrono::steady_clock::now();
            pass_a.disable();
            samples_ns.push_back(static_cast<double>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count()
            ));
        }
    }
    const auto va = pass_a.read_values();
    counts.cycles              = va[0];
    counts.instructions        = va[1];
    counts.l1d_load_misses     = va[2];
    counts.l2_demand_dc_misses = va[3];

    // Pass B: L3-miss local DRAM fills, dTLB-load-misses, branches, branch-misses
    pass_b.reset();
    if (!has_pre_work && !flusher) {
        pass_b.enable();
        for (uint32_t s = 0; s < samples; ++s) {
            work_fn(iter++);
            bench::clobber_memory();
        }
        pass_b.disable();
    } else {
        for (uint32_t s = 0; s < samples; ++s) {
            pre_fn(iter);
            if (flusher) bench::do_not_optimize(flusher->flush());
            pass_b.enable();
            work_fn(iter++);
            bench::clobber_memory();
            pass_b.disable();
        }
    }
    const auto vb = pass_b.read_values();
    counts.l3_miss_dram_fills = vb[0];
    counts.dtlb_load_misses   = vb[1];
    counts.branches           = vb[2];
    counts.branch_misses      = vb[3];

    std::sort(samples_ns.begin(), samples_ns.end());
    out_p50_ns = samples_ns.empty() ? 0.0 : samples_ns[samples_ns.size() / 2];
    return counts;
}

int run_pmu_roi_suite(const CliConfig& cfg, std::ostream& out) {
    const bench::EnvCheckResult env_check = bench::check_benchmark_env();
    const char* env_str = env_check.ok ? "VALID" : "INVALID";
    out << "env_valid,pipeline,workload,cache_mode,num_sensors,frames_per_tick,samples,"
        << "p50_ns,cycles,instructions,ipc,insn_per_op,l1d_load_misses,l2_demand_dc_misses,"
        << "l3_miss_dram_fills,dtlb_load_misses,branches,branch_misses,branch_miss_pct\n";

    bench::ColdCacheFlusher flusher(64ULL * 1024ULL * 1024ULL);
    constexpr uint64_t kTimeoutNs = 1'000'000ULL;

    auto run_case = [&](const std::string& pname, const std::string& wl, uint32_t n, uint32_t f, uint32_t samp, bool cold) {
        const auto tbl = bench::SignalTable::make_synthetic(n, bench::IdMappingMode::Dense, 42ULL);
        const auto rb  = build_rotating_batches(tbl, f, 16u, 42ULL);
        const uint32_t ring = static_cast<uint32_t>(rb.ticks.size());
        auto pipe = bench::make_pipeline_by_name(pname);
        pipe->init_with_table(tbl);
        pipe->process_batch(rb.prime);

        double p50_ns = 0.0;
        bench::PmuRoiCounts pm{};
        bench::ColdCacheFlusher* fl = cold ? &flusher : nullptr;

        if (wl == "ingest") {
            pm = measure_pmu_roi(
                [](uint32_t) {},
                [&](uint32_t it) { pipe->process_batch(rb.ticks[it % ring]); },
                20u, samp, false, fl, p50_ns
            );
            g_sink_f = pipe->get_filtered_value(n - 1);
        } else if (wl == "fusion" || wl == "fusion_aged") {
            uint64_t sim_now = rb.prime.back().timestamp_ns;
            pm = measure_pmu_roi(
                [&](uint32_t it) {
                    const auto& b = rb.pre_ticks[it % ring];
                    pipe->process_batch(b);
                    sim_now = b.empty() ? (sim_now + 10'000'000ULL) : (b.back().timestamp_ns + 500'000ULL);
                },
                [&](uint32_t) { pipe->run_fusion_tick(sim_now, kTimeoutNs); },
                30u, samp, true, fl, p50_ns
            );
            g_sink_f = pipe->get_fused_value(n - 1);
        } else if (wl == "hybrid") {
            pm = measure_pmu_roi(
                [](uint32_t) {},
                [&](uint32_t it) {
                    const auto& b = rb.ticks[it % ring];
                    pipe->process_batch(b);
                    const uint64_t now_ns = b.empty() ? 2'000'000'000ULL : (b.back().timestamp_ns + 500'000ULL);
                    pipe->run_fusion_tick(now_ns, kTimeoutNs);
                },
                20u, samp, false, fl, p50_ns
            );
            g_sink_f = pipe->get_fused_value(n - 1);
        } else if (wl == "branch") {
            uint64_t sim_now = rb.prime.back().timestamp_ns;
            pm = measure_pmu_roi(
                [&](uint32_t it) {
                    const auto& b = rb.pre_ticks[it % ring];
                    pipe->process_batch(b);
                    sim_now = b.empty() ? (sim_now + 10'000'000ULL) : (b.back().timestamp_ns + 500'000ULL);
                },
                [&](uint32_t) { pipe->run_branch_heavy_tick(sim_now); },
                30u, samp, true, fl, p50_ns
            );
            g_sink_f = pipe->get_fused_value(n - 1);
        }

        if (!pm.supported) {
            std::cerr << "[FAIL] perf_event_open failed (check perf_event_paranoid<=1)\n";
            return false;
        }
        const double ops = (wl == "ingest")
            ? static_cast<double>(samp) * static_cast<double>(f)
            : (wl == "hybrid")
                ? static_cast<double>(samp) * static_cast<double>(f + n)
                : static_cast<double>(samp) * static_cast<double>(n);
        const double insn_per_op = ops > 0.0 ? static_cast<double>(pm.instructions) / ops : 0.0;

        out << env_str << "," << pname << "," << wl << "," << (cold ? "cold" : "warm") << ","
            << n << "," << f << "," << samp << ","
            << std::fixed << std::setprecision(2) << p50_ns << ","
            << pm.cycles << "," << pm.instructions << ","
            << std::setprecision(3) << pm.ipc() << ","
            << std::setprecision(2) << insn_per_op << ","
            << pm.l1d_load_misses << "," << pm.l2_demand_dc_misses << ","
            << pm.l3_miss_dram_fills << "," << pm.dtlb_load_misses << ","
            << pm.branches << "," << pm.branch_misses << ","
            << std::setprecision(3) << pm.branch_miss_pct() << "\n";
        return true;
    };

    const std::vector<std::string> pipes = {"OOP_Polymorphic", "OOP_Encapsulated", "Manual_SoA_HotCold", "ECS_EnTT"};

    // 1. Ingest warm (N=1k, 25k, 250k @ F=5000) + EnTT ingest ablation (@ N=250k) + cold (@ N=250k)
    for (uint32_t n : {1000u, 25000u, 250000u}) {
        for (const auto& p : pipes) {
            if (!run_case(p, "ingest", n, 5000u, 2000u, false)) return 1;
        }
    }
    for (const auto& p : {"ECS_EnTT_ViewGet", "ECS_EnTT_RegistryGet"}) {
        if (!run_case(p, "ingest", 250000u, 5000u, 2000u, false)) return 1;
    }
    for (const auto& p : pipes) {
        if (!run_case(p, "ingest", 250000u, 5000u, 200u, true)) return 1;
    }

    // 2. Fusion warm (N=250k) + ECS fusion iteration ablation (PoolEach, ViewEach, RawPages) + cold (N=250k) + N=2M appendix
    for (const auto& p : pipes) {
        if (!run_case(p, "fusion", 250000u, 5000u, 1000u, false)) return 1;
    }
    for (const auto& p : {"ECS_EnTT_PoolEach", "ECS_EnTT_ViewEach", "ECS_EnTT_RawPages"}) {
        if (!run_case(p, "fusion", 250000u, 5000u, 1000u, false)) return 1;
    }
    for (const auto& p : pipes) {
        if (!run_case(p, "fusion", 250000u, 5000u, 200u, true)) return 1;
    }
    if (cfg.appendix_2m) {
        for (const auto& p : {"OOP_Polymorphic", "OOP_Encapsulated", "Manual_SoA_HotCold", "ECS_EnTT", "ECS_EnTT_RawPages"}) {
            if (!run_case(p, "fusion", 2'000'000u, 5000u, 100u, false)) return 1;
        }
    }

    // 3. Branch-heavy warm across N + cold @ N=250k + N=2M appendix (all 5 core+RawPages variants)
    const std::vector<std::string> branch_pipes = all_core_and_rawpages_pipelines();
    for (uint32_t n : {1000u, 10000u, 50000u, 250000u}) {
        for (const auto& p : branch_pipes) {
            if (!run_case(p, "branch", n, 5000u, 1000u, false)) return 1;
        }
    }
    for (const auto& p : branch_pipes) {
        if (!run_case(p, "branch", 250000u, 5000u, 200u, true)) return 1;
    }
    if (cfg.appendix_2m) {
        for (const auto& p : branch_pipes) {
            if (!run_case(p, "branch", 2'000'000u, 5000u, 100u, false)) return 1;
        }
    }

    // 4. Hybrid cycle @ N=250k, F=20,000 (superadditivity diagnosis)
    for (const auto& p : pipes) {
        if (!run_case(p, "hybrid", 250000u, 20000u, 500u, false)) return 1;
    }

    // 5. Aged heap fusion @ N=250k (Poly bimodality diagnosis)
    {
        AgedHeapGuard heap_guard(0xA9E0FACE1234ULL);
        for (const auto& p : {"OOP_Polymorphic", "OOP_Encapsulated"}) {
            if (!run_case(p, "fusion_aged", 250000u, 5000u, 1000u, false)) return 1;
        }
    }
    return 0;
}

void print_branch_stats(const char* label, const bench::PassBranchStats& s) {
    const auto& m = s.mean;
    std::fprintf(stderr, "branch fractions %-10s high>450 %.4f  low<50 %.4f  mid %.4f  spike %.4f  stale %.4f\n",
                 label, m.high_frac, m.low_frac, m.mid_frac, m.spike_frac, m.stale_frac);
}

/// Signals grouped by the value branch they spend most ticks in, plus spike and timeout shares.
void print_signal_breakdown(const bench::PassBranchStats& s, const std::vector<std::string>& names) {
    std::string low, mid, high, spike, old;
    auto add = [](std::string& list, const std::string& name, uint32_t count, uint32_t ticks, bool always_show) {
        if (count == 0) return;
        list += " " + name;
        if (always_show || count != ticks) {
            char pct[16];
            std::snprintf(pct, sizeof(pct), "(%.0f%%)", 100.0 * count / ticks);
            list += pct;
        }
    };
    for (std::size_t i = 0; i < names.size(); ++i) {
        const auto& t = s.signals[i];
        if (t.high >= t.mid && t.high >= t.low) add(high, names[i], t.high, s.ticks, false);
        else if (t.low >= t.mid) add(low, names[i], t.low, s.ticks, false);
        else add(mid, names[i], t.mid, s.ticks, false);
        add(spike, names[i], t.spike, s.ticks, true);
        add(old, names[i], t.older_than_timeout, s.ticks, true);
    }
    std::fprintf(stderr, "signals in the timed pass (share of ticks in that branch if not all of them)\n");
    std::fprintf(stderr, "  low<50  :%s\n  mid     :%s\n  high>450:%s\n", low.c_str(), mid.c_str(), high.c_str());
    std::fprintf(stderr, "  spike flag set:%s\n  older than 250 ms at the fusion tick:%s\n",
                 spike.empty() ? " none" : spike.c_str(), old.empty() ? " none" : old.c_str());
}

int run_trace_replay(const CliConfig& cfg, RunContext& ctx, std::ostream& out,
                     const std::string& meta_path, const bench::EnvCheckResult& env_check) {
    if (cfg.trace_path.empty()) {
        throw std::invalid_argument("--mode trace_replay needs --trace <file>");
    }
    const auto table = bench::SignalTable::from_yaml(cfg.signals_path);
    const uint32_t n = table.size();
    std::vector<std::string> names(n);
    for (const auto& node : YAML::LoadFile(cfg.signals_path)["signals"]) {
        names.at(node["dense_idx"].as<uint32_t>()) = node["name"].as<std::string>();
    }

    bench::TraceReplay replay(cfg.trace_path, table, cfg.frames_per_tick);
    bench::ReplayPass pass = replay.make_pass();
    const std::size_t ticks = replay.ticks_per_pass();
    const uint32_t warmup = std::max<uint32_t>(1u, cfg.warmup_passes);
    const uint32_t samples = cfg.quick ? 30u : cfg.tail_samples;

    std::vector<std::string> ordered =
        cfg.pipelines_arg.empty() ? all_core_and_rawpages_pipelines() : split_csv_arg(cfg.pipelines_arg);
    maybe_shuffle_pipelines(ordered, cfg.order_seed);
    ctx.recorded_pipeline_order = ordered;
    ctx.last_signal_table_bytes = static_cast<uint32_t>(table.lookup_table_bytes());

    // Branch fractions: an untimed replay of pass 0 and of the first timed pass. State
    // evolves identically in every pipeline, so one reference pipeline is enough.
    {
        auto ref = bench::make_pipeline_by_name("Manual_SoA_HotCold");
        ref->init_with_table(table);
        ref->process_batch(replay.priming());
        std::vector<uint64_t> last_frame(n, replay.priming().front().timestamp_ns);
        bench::PassBranchStats first, timed;
        replay.reset();
        for (uint32_t p = 0; p <= warmup; ++p) {
            replay.fill_next_pass(pass);
            auto stats = bench::run_pass_with_branch_stats(*ref, pass, table, last_frame);
            if (p == 0) first = stats;
            if (p == warmup) timed = std::move(stats);
        }
        bench::PassBranchStats diff = timed;
        diff.mean.high_frac -= first.mean.high_frac;
        diff.mean.low_frac -= first.mean.low_frac;
        diff.mean.mid_frac -= first.mean.mid_frac;
        diff.mean.spike_frac -= first.mean.spike_frac;
        diff.mean.stale_frac -= first.mean.stale_frac;
        print_branch_stats("first pass", first);
        print_branch_stats("timed pass", timed);
        print_branch_stats("difference", diff);
        print_signal_breakdown(timed, names);
        ctx.branch_summaries.emplace_back("trace_first_pass_mean", first.mean);
        ctx.branch_summaries.emplace_back("trace_timed_pass_mean", timed.mean);
    }

    const uint32_t mean_frames = static_cast<uint32_t>(
        std::llround(static_cast<double>(replay.frame_count()) / static_cast<double>(ticks)));
    std::fprintf(stderr, "trace: %zu frames, %zu ticks per pass, %u signals, %u samples of one pass, "
                 "timer overhead %.1f ns\n", replay.frame_count(), ticks, n, samples, ctx.timer_overhead_ns);

    uint64_t expected_hash = 0;
    bool have_hash = false;
    for (const auto& pname : ordered) {
        auto pipe = bench::make_pipeline_by_name(pname);
        pipe->init_with_table(table);
        pipe->process_batch(replay.priming());
        const double active = compute_active_fraction(*pipe, n);
        replay.reset();

        bench::MeasureOptions opts;
        opts.warmup_iters      = warmup;
        opts.samples           = samples;
        opts.allow_batching    = false;  // one sample = one pass
        opts.timer_overhead_ns = ctx.timer_overhead_ns;
        opts.read_allocs       = &read_global_allocs;

        const auto st = bench::measure_workload(
            [&](uint32_t) { replay.fill_next_pass(pass); },  // untimed
            [&](uint32_t) { bench::run_replay_pass(*pipe, pass); },
            opts);

        const uint64_t hash = bench::pipeline_state_hash(*pipe, n);
        if (have_hash && hash != expected_hash) {
            std::fprintf(stderr, "[FAIL] final state of %s differs from the first pipeline\n", pipe->name());
            return 1;
        }
        expected_hash = hash;
        have_hash = true;

        write_csv_row(out, cfg.run_id, ctx.env_valid, pipe->name(), pipe->display_name(),
                      "trace_replay", "pass", table.mode(),
                      cfg.frames_per_tick ? "trace_frames" : "trace_windows",
                      n, cfg.frames_per_tick ? cfg.frames_per_tick : mean_frames, active, 0, 0, false, st, hash);
        char p99[32] = "";  // only with at least 10,000 unbatched samples
        if (st.valid_p99) std::snprintf(p99, sizeof(p99), ", p99 %.0f ns", st.p99_ns);
        std::fprintf(stderr, "%-20s pass p50 %10.0f ns, IQR %8.0f ns%s, average per %s %6.1f ns, steady_allocs %llu\n",
                     pipe->name(), st.p50_ns, st.iqr_ns, p99, cfg.frames_per_tick ? "tick" : "window",
                     st.p50_ns / static_cast<double>(ticks), static_cast<unsigned long long>(st.steady_allocs));
        record_footprint_once(ctx, *pipe);
    }

    if (!meta_path.empty()) {
        bench::TraceMetadata trace;
        trace.trace_path        = cfg.trace_path;
        trace.trace_sha256      = bench::sha256_file_hex(cfg.trace_path);
        trace.signals_path      = cfg.signals_path;
        trace.frame_count       = replay.frame_count();
        trace.duration_s        = static_cast<double>(replay.duration_ns()) * 1e-9;
        trace.signal_count      = n;
        trace.ticks_per_pass    = ticks;
        trace.frames_per_tick   = cfg.frames_per_tick;
        trace.window_ns         = cfg.frames_per_tick ? 0 : bench::kTraceWindowNs;
        trace.fusion_timeout_ns = bench::kTraceFusionTimeoutNs;
        trace.warmup_passes     = warmup;
        bench::write_metadata_json(meta_path, cfg.mode, cfg.raw_cli, ctx.timer_overhead_ns,
                                   ctx.recorded_pipeline_order, ctx.last_signal_table_bytes, ctx.footprints,
                                   ctx.branch_summaries, nullptr, &env_check, &trace);
    }
    return 0;
}

// ---------------------------------------------------------------------------
// --mode trace_scale: a trace replicated to R copies, and matched synthetic traffic
// ---------------------------------------------------------------------------
constexpr const char* kTraceScaleExtraHeader =
    ",workload_origin,window_order,replicas,timed_unit,windows_per_sample,per_window_ns,start_window,"
    "br_high_gt450,br_low_lt50,br_mid,br_spike,br_stale\n";

/// One traffic condition. Position t counts windows of the run: t < warmup is warm-up,
/// later windows take their content from the launch's start window onwards.
struct ScaleWorkload {
    std::string origin, order, traffic;
    std::unique_ptr<bench::ReplicatedTrace> trace;        // null for synthetic traffic
    bench::SignalTable                      synth_table;
    std::unique_ptr<bench::SyntheticSource> synth;
    std::vector<bench::CanFrame>            priming;
    std::size_t windows = 0;      // per pass
    std::size_t max_frames = 0;
    uint32_t    frames = 0;       // mean (synthetic: exact) frames per window
    uint64_t    skipped = 0;      // synthetic windows dropped to reach the start window

    const bench::SignalTable& table() const { return trace ? trace->table() : synth_table; }

    void reset() {
        if (synth) synth->reset();
        skipped = 0;
    }

    void fill(uint64_t t, uint64_t warmup, uint64_t start, std::vector<bench::CanFrame>& out, uint64_t& now_ns) {
        if (trace) {
            trace->fill_window(t < warmup ? t : start + (t - warmup), t, out);
            now_ns = trace->window_end_ns(t);
            return;
        }
        if (t >= warmup) {
            for (; skipped < start; ++skipped) synth->next_batch(out, frames);
        }
        synth->next_batch(out, frames);
        // Keep time continuous across the skipped windows.
        const uint64_t gap = skipped * bench::kTraceWindowNs;
        for (auto& frame : out) frame.timestamp_ns -= gap;
        now_ns = synth->current_time_ns() - gap;
    }
};

enum class ScaleStage { Hybrid, Ingest, Fusion, Branch };

int run_trace_scale(const CliConfig& cfg, RunContext& ctx, std::ostream& out,
                    const std::string& meta_path, const bench::EnvCheckResult& env_check) {
    if (cfg.trace_path.empty()) {
        throw std::invalid_argument("--mode trace_scale needs --trace <clean candump>");
    }
    const auto base = bench::SignalTable::from_yaml(cfg.signals_path);
    const uint32_t replicas = cfg.replicas;
    const uint32_t n = base.size() * replicas;
    const bool unit_pass = replicas == 1;  // one window at R = 1 is far below the timer floor

    std::vector<std::string> conditions = split_csv_arg(cfg.conditions_arg);
    if (conditions.empty()) {
        conditions = {"shuffled", "sorted_by_id", "synthetic"};
        if (replicas == 1) conditions.push_back("single");
    }
    std::vector<std::string> ordered =
        cfg.pipelines_arg.empty() ? all_core_and_rawpages_pipelines() : split_csv_arg(cfg.pipelines_arg);
    maybe_shuffle_pipelines(ordered, cfg.order_seed);
    ctx.recorded_pipeline_order = ordered;

    std::string header = kHardenedHeader;
    header.pop_back();
    out << header << kTraceScaleExtraHeader;

    std::ostringstream conditions_json;
    conditions_json << "[";
    uint64_t trace_frames = 0;
    double trace_duration_s = 0.0;
    std::size_t windows_per_pass = 0;

    for (std::size_t c = 0; c < conditions.size(); ++c) {
        const std::string& condition = conditions[c];
        ScaleWorkload w;
        {
            const bench::TraceReplay info(cfg.trace_path, base);
            w.windows = info.ticks_per_pass();
            trace_frames = info.frame_count();
            trace_duration_s = static_cast<double>(info.duration_ns()) * 1e-9;
        }
        windows_per_pass = w.windows;
        if (condition == "shuffled" || condition == "sorted_by_id") {
            w.trace = std::make_unique<bench::ReplicatedTrace>(
                cfg.trace_path, base, replicas,
                condition == "shuffled" ? bench::WindowOrder::Shuffled : bench::WindowOrder::SortedById);
            w.origin = "sim_replicated";
            w.order = condition;
            w.traffic = "trace";
        } else if (condition == "single") {
            if (replicas != 1) throw std::invalid_argument("condition 'single' needs --replicas 1");
            w.trace = std::make_unique<bench::ReplicatedTrace>(
                cfg.single_trace_path, base, 1, bench::WindowOrder::SortedById);
            w.origin = "sim_single";
            w.order = "sorted_by_id";
            w.traffic = "trace";
        } else if (condition == "synthetic") {
            // Same CAN IDs, periods, tick and window count; frames per window equal to the
            // replicated mean; Phase 1 value encoding and generator.
            w.synth_table = bench::SignalTable::replicate(base, replicas, true);
            w.synth = std::make_unique<bench::SyntheticSource>(w.synth_table);
            w.origin = "synthetic_matched";
            w.order = "synthetic_periodic";
            w.traffic = "periodic";
        } else {
            throw std::invalid_argument("unknown condition: " + condition);
        }
        if (w.trace) {
            w.priming = w.trace->priming();
            w.max_frames = w.trace->max_window_frames();
            w.frames = static_cast<uint32_t>(std::llround(w.trace->mean_frames_per_window()));
        } else {
            bench::build_priming_batch(w.synth_table, w.priming, 1'000'000'000ULL);
            const bench::TraceReplay info(cfg.trace_path, base);
            w.frames = static_cast<uint32_t>(std::llround(
                static_cast<double>(info.frame_count()) * replicas / static_cast<double>(w.windows)));
            w.max_frames = w.frames;
        }

        const std::size_t wps = unit_pass ? w.windows : 1;
        const uint32_t samples = cfg.scale_samples ? cfg.scale_samples
                                 : cfg.quick       ? (unit_pass ? 30u : 200u)
                                 : replicas <= 1000 ? cfg.tail_samples : 1200u;
        const uint64_t wanted = cfg.warmup_windows ? cfg.warmup_windows : (replicas <= 1000 ? w.windows : 1000u);
        const auto warmup_iters = static_cast<uint32_t>((wanted + wps - 1) / wps);
        const uint64_t warmup = static_cast<uint64_t>(warmup_iters) * wps;
        const uint64_t start = cfg.start_window % w.windows;

        std::vector<bench::CanFrame> buffer;
        buffer.reserve(w.max_frames);
        uint64_t now_ns = 0;

        // Untimed pre-check over one full pass.
        bench::LookupCheck check;
        bench::check_lookups(w.priming, w.table(), n, check);
        w.reset();
        for (uint64_t t = 0; t < w.windows; ++t) {
            w.fill(t, 0, 0, buffer, now_ns);
            bench::check_lookups(buffer, w.table(), n, check);
        }
        if (check.misses || check.out_of_range) {
            std::fprintf(stderr, "[FAIL] %s: %llu lookup misses, %llu channel indices out of range\n",
                         condition.c_str(), static_cast<unsigned long long>(check.misses),
                         static_cast<unsigned long long>(check.out_of_range));
            return 1;
        }

        // Branch fractions and access order of the timed windows (at most one pass of them),
        // from an untimed replay. State evolves identically in every pipeline and row.
        bench::BranchFractions bf{};
        bench::AccessPattern access{};
        const uint64_t observed = std::min<uint64_t>(static_cast<uint64_t>(samples) * wps, w.windows);
        {
            auto ref = bench::make_pipeline_by_name("Manual_SoA_HotCold");
            ref->init_with_table(w.table());
            ref->process_batch(w.priming);
            w.reset();
            bf.total_channels = n;
            for (uint64_t t = 0; t < warmup + observed; ++t) {
                w.fill(t, warmup, start, buffer, now_ns);
                bench::run_replay_tick(*ref, buffer, now_ns);
                if (t < warmup) continue;
                const auto f = bench::compute_branch_fractions(*ref, n);
                const auto a = bench::measure_access_pattern(buffer, w.table());
                const double share = 1.0 / static_cast<double>(observed);
                bf.high_frac += f.high_frac * share;
                bf.low_frac += f.low_frac * share;
                bf.mid_frac += f.mid_frac * share;
                bf.spike_frac += f.spike_frac * share;
                bf.stale_frac += f.stale_frac * share;
                access.ascending_share += a.ascending_share * share;
                access.mean_index_step += a.mean_index_step * share;
            }
        }
        const std::string label = w.origin + "/" + w.order;
        ctx.branch_summaries.emplace_back(label, bf);
        ctx.last_signal_table_bytes = static_cast<uint32_t>(w.table().lookup_table_bytes());
        std::fprintf(stderr, "%s: N=%u, %u frames/window, %u samples of one %s, start window %llu\n",
                     label.c_str(), n, w.frames, samples, unit_pass ? "pass" : "window",
                     static_cast<unsigned long long>(start));
        std::fprintf(stderr, "  branch high>450 %.4f  low<50 %.4f  mid %.4f  spike %.4f  stale %.4f; "
                     "ascending %.3f, mean index step %.0f\n", bf.high_frac, bf.low_frac, bf.mid_frac,
                     bf.spike_frac, bf.stale_frac, access.ascending_share, access.mean_index_step);

        std::vector<std::pair<ScaleStage, const char*>> rows = {{ScaleStage::Hybrid, "hybrid"}};
        if (!unit_pass) {
            rows.insert(rows.end(), {{ScaleStage::Ingest, "ingest_only"},
                                     {ScaleStage::Fusion, "fusion_tick_only"},
                                     {ScaleStage::Branch, "branch_heavy"}});
        }

        uint64_t expected_hash = 0;
        bool have_hash = false;
        bench::ReplayPass pass;
        if (unit_pass) {
            pass.ticks.resize(w.windows);
            for (auto& tick : pass.ticks) tick.reserve(w.max_frames);
            pass.now_ns.assign(w.windows, 0);
        }
        for (const auto& pname : ordered) {
            for (const auto& [stage, workload] : rows) {
                // Only one pipeline is alive at a time.
                auto pipe = bench::make_pipeline_by_name(pname);
                pipe->init_with_table(w.table());
                pipe->process_batch(w.priming);
                const double active = compute_active_fraction(*pipe, n);
                w.reset();

                constexpr uint64_t kTimeout = bench::kTraceFusionTimeoutNs;
                uint64_t pending_now = 0;
                bool pending = false;
                // Stages that follow the timed one run untimed before the next window.
                auto finish = [&] {
                    if (!pending) return;
                    if (stage == ScaleStage::Ingest) pipe->run_fusion_tick(pending_now, kTimeout);
                    pipe->run_branch_heavy_tick(pending_now);
                    pending = false;
                };
                auto before = [&](uint32_t iter) {
                    finish();
                    if (unit_pass) {
                        for (std::size_t i = 0; i < w.windows; ++i) {
                            w.fill(iter * wps + i, warmup, start, pass.ticks[i], pass.now_ns[i]);
                        }
                        return;
                    }
                    w.fill(iter, warmup, start, buffer, now_ns);
                    if (stage == ScaleStage::Fusion || stage == ScaleStage::Branch) pipe->process_batch(buffer);
                    if (stage == ScaleStage::Branch) pipe->run_fusion_tick(now_ns, kTimeout);
                };
                auto timed = [&](uint32_t) {
                    switch (stage) {
                        case ScaleStage::Hybrid:
                            if (unit_pass) bench::run_replay_pass(*pipe, pass);
                            else bench::run_replay_tick(*pipe, buffer, now_ns);
                            return;
                        case ScaleStage::Ingest: pipe->process_batch(buffer); break;
                        case ScaleStage::Fusion: pipe->run_fusion_tick(now_ns, kTimeout); break;
                        case ScaleStage::Branch: pipe->run_branch_heavy_tick(now_ns); return;
                    }
                    pending_now = now_ns;
                    pending = true;
                };

                bench::MeasureOptions opts;
                opts.warmup_iters      = warmup_iters;
                opts.samples           = samples;
                opts.allow_batching    = false;
                opts.timer_overhead_ns = ctx.timer_overhead_ns;
                opts.read_allocs       = &read_global_allocs;
                const auto st = bench::measure_workload(before, timed, opts);
                finish();

                const uint64_t hash = bench::pipeline_state_hash(*pipe, n);
                if (have_hash && hash != expected_hash) {
                    std::fprintf(stderr, "[FAIL] final state differs: %s %s\n", pipe->name(), workload);
                    return 1;
                }
                expected_hash = hash;
                have_hash = true;

                const double per_window = st.p50_ns / static_cast<double>(wps);
                std::ostringstream row;
                write_csv_row(row, cfg.run_id, ctx.env_valid, pipe->name(), pipe->display_name(), workload,
                              stage == ScaleStage::Hybrid ? "ingest+fusion+branch"
                              : stage == ScaleStage::Ingest ? "ingest"
                              : stage == ScaleStage::Fusion ? "fusion" : "branch",
                              w.table().mode(), w.traffic, n, w.frames, active, 0, 0, false, st, hash);
                std::string line = row.str();
                line.pop_back();
                out << line << ',' << w.origin << ',' << w.order << ',' << replicas << ','
                    << (unit_pass ? "pass" : "window") << ',' << wps << ',' << std::fixed << std::setprecision(2)
                    << per_window << ',' << start << ',' << std::setprecision(4) << bf.high_frac << ','
                    << bf.low_frac << ',' << bf.mid_frac << ',' << bf.spike_frac << ',' << bf.stale_frac << '\n';
                std::fprintf(stderr, "  %-20s %-16s p50 %11.0f ns, per window %11.1f ns, steady_allocs %llu\n",
                             pipe->name(), workload, st.p50_ns, per_window,
                             static_cast<unsigned long long>(st.steady_allocs));
                record_footprint_once(ctx, *pipe);
            }
        }

        conditions_json << (c ? ",\n      " : "\n      ") << "{\"workload_origin\": \"" << w.origin
                        << "\", \"window_order\": \"" << w.order << "\", \"frames_per_window\": " << w.frames
                        << ", \"samples\": " << samples << ", \"warmup_windows\": " << warmup
                        << ", \"start_window\": " << start << ", \"observed_windows\": " << observed
                        << ", \"ascending_share\": " << access.ascending_share
                        << ", \"mean_index_step\": " << access.mean_index_step
                        << ", \"lookup_misses\": " << check.misses
                        << ", \"out_of_range\": " << check.out_of_range;
        if (w.origin == "sim_replicated") {
            conditions_json << ", \"label\": \"multiplexed, not simulated\", \"copies_sharing_shift\": "
                            << w.trace->copies_sharing_shift();
        } else if (w.origin == "sim_single") {
            conditions_json << ", \"trace_sha256\": \"" << bench::sha256_file_hex(cfg.single_trace_path) << "\"";
        } else {
            conditions_json << ", \"matching\": \"same CAN IDs, periods, tick and window count as the replicated "
                               "trace; frames per window = replicated mean; default scale and offset\"";
        }
        conditions_json << "}";
    }
    conditions_json << "\n    ]";

    if (!meta_path.empty()) {
        bench::TraceMetadata trace;
        trace.trace_path        = cfg.trace_path;
        trace.trace_sha256      = bench::sha256_file_hex(cfg.trace_path);
        trace.signals_path      = cfg.signals_path;
        trace.frame_count       = trace_frames;
        trace.duration_s        = trace_duration_s;
        trace.signal_count      = base.size();
        trace.ticks_per_pass    = windows_per_pass;
        trace.window_ns         = bench::kTraceWindowNs;
        trace.fusion_timeout_ns = bench::kTraceFusionTimeoutNs;
        trace.conditions_json   = conditions_json.str();
        bench::write_metadata_json(meta_path, cfg.mode, cfg.raw_cli, ctx.timer_overhead_ns,
                                   ctx.recorded_pipeline_order, ctx.last_signal_table_bytes, ctx.footprints,
                                   ctx.branch_summaries, nullptr, &env_check, &trace);
    }
    return 0;
}

void print_runtime_estimate() {
    std::cout << "=== Hardened Benchmark Runtime Estimate (Zen 3, single pinned core) ===\n"
              << "1) N x F Regime Map (10 N x 5 F = 50 cells, 4 pipelines + lookup_only, 1000 samples):\n"
              << "   - Single launch: ~40-50 s  |  10 launches: ~7-8 min\n"
              << "2) Selected Unbatched Tail Cells (5 cells: 1k/100, 10k/1000, 10k/natural, 50k/1000 sparse, 250k/1000, >=10k samples):\n"
              << "   - Single launch: ~35-50 s  |  10 launches: ~6-8 min\n"
              << "3) Separated Churn Matrix (N={25k,250k} x D={1,10,50}% x C={1,10,50}%, 8 variants, 1k samples):\n"
              << "   - Single launch: ~10-15 s  |  10 launches: ~1.5-2.5 min\n"
              << "4) Branch-Heavy Sweep (N={1k,10k,50k,100k,250k}, F=5000, 1k samples):\n"
              << "   - Single launch: ~12-18 s  |  10 launches: ~2-3 min\n"
              << "5) Cold-Cache Comparison (--cold-cache, 64 MiB flush, N={10k,50k,250k}, 300 samples):\n"
              << "   - Single launch: ~20-30 s  |  10 launches: ~3.5-5 min\n"
              << "TOTAL FULL 10-LAUNCH SUITE: ~20-26 min\n"
              << "TOTAL --quick SUITE (1 launch, reduced grid & samples): ~10-15 s\n";
}

CliConfig parse_args(int argc, char** argv) {
    CliConfig cfg;
    std::ostringstream cli_oss;
    for (int i = 0; i < argc; ++i) {
        if (i > 0) cli_oss << ' ';
        cli_oss << argv[i];
    }
    cfg.raw_cli = cli_oss.str();

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto need_val = [&](const std::string& flag) -> std::string {
            if (i + 1 >= argc) {
                throw std::invalid_argument("Missing value for " + flag);
            }
            return argv[++i];
        };

        if (arg == "--legacy")               cfg.legacy = true;
        else if (arg == "--stress")          cfg.legacy_stress = true;
        else if (arg == "--quick")           cfg.quick = true;
        else if (arg == "--cold-cache")      cfg.cold_cache = true;
        else if (arg == "--appendix-stress") cfg.appendix_2m = true;
        else if (arg == "--force-env")       cfg.force_env = true;
        else if (arg == "--estimate")        cfg.mode = "estimate";
        else if (arg == "--mode")            cfg.mode = need_val(arg);
        else if (arg == "--mapping")         cfg.mapping_arg = need_val(arg);
        else if (arg == "--traffic")         cfg.traffic_arg = need_val(arg);
        else if (arg == "--pipelines")       cfg.pipelines_arg = need_val(arg);
        else if (arg == "--out")             cfg.out_csv = need_val(arg);
        else if (arg == "--meta-out")        cfg.meta_out = need_val(arg);
        else if (arg == "--run-id")          cfg.run_id = static_cast<uint32_t>(std::stoul(need_val(arg)));
        else if (arg == "--order-seed")      cfg.order_seed = std::stoull(need_val(arg));
        else if (arg == "--samples")         cfg.tail_samples = static_cast<uint32_t>(std::stoul(need_val(arg)));
        else if (arg == "--regime-samples")  cfg.regime_samples = static_cast<uint32_t>(std::stoul(need_val(arg)));
        else if (arg == "--headroom-pct")    cfg.headroom_pct = std::stod(need_val(arg));
        else if (arg == "--heap-state")      cfg.heap_state = need_val(arg);
        else if (arg == "--trace")           cfg.trace_path = need_val(arg);
        else if (arg == "--signals")         cfg.signals_path = need_val(arg);
        else if (arg == "--frames-per-tick") cfg.frames_per_tick = static_cast<uint32_t>(std::stoul(need_val(arg)));
        else if (arg == "--warmup-passes")   cfg.warmup_passes = static_cast<uint32_t>(std::stoul(need_val(arg)));
        else if (arg == "--replicas")        cfg.replicas = static_cast<uint32_t>(std::stoul(need_val(arg)));
        else if (arg == "--conditions")      cfg.conditions_arg = need_val(arg);
        else if (arg == "--single-trace")    cfg.single_trace_path = need_val(arg);
        else if (arg == "--start-window")    cfg.start_window = std::stoull(need_val(arg));
        else if (arg == "--warmup-windows")  cfg.warmup_windows = std::stoull(need_val(arg));
        else if (arg == "--scale-samples")   cfg.scale_samples = static_cast<uint32_t>(std::stoul(need_val(arg)));
        else if (arg == "--single") {
            cfg.mode = "single";
            if (i + 4 < argc) {
                cfg.single_pipe     = argv[++i];
                cfg.single_workload = argv[++i];
                cfg.single_sensors  = static_cast<uint32_t>(std::stoul(argv[++i]));
                cfg.single_frames   = static_cast<uint32_t>(std::stoul(argv[++i]));
            }
        } else if (arg == "--help" || arg == "-h") {
            std::cout << "Usage: sensor_bench [options]\n"
                      << "  --legacy [--stress | --single PIPE WL N F]\n"
                      << "  --mode <all|regime|tail|churn|churn_low|branch|cold|bridge|headroom|hybrid_breakdown|heap_bimodality|vehicle_scale|pmu_roi|single|estimate|trace_replay>\n"
                      << "  trace_replay: --trace <candump> [--signals <yaml>] [--frames-per-tick <n>] [--warmup-passes <n>]\n"
                      << "  trace_scale: --trace <clean candump> [--replicas <R>] [--conditions <csv>] [--start-window <n>]\n"
                      << "               [--warmup-windows <n>] [--scale-samples <n>] [--single-trace <candump>]\n"
                      << "  --mapping <dense|sparse|both>  --traffic <periodic|natural>\n"
                      << "  --pipelines <csv>  --order-seed <u64>  --run-id <u32>\n"
                      << "  --samples <u32>  --regime-samples <u32>  --headroom-pct <pct>  --heap-state <fresh|aged|both>\n"
                      << "  --cold-cache  --quick  --appendix-stress  --force-env  --estimate\n"
                      << "  --out <csv>  --meta-out <json>\n";
            std::exit(0);
        } else {
            throw std::invalid_argument("Unknown CLI argument: " + arg);
        }
    }

    if (cfg.legacy && cfg.mode == "all") {
        cfg.mode = "legacy";
    }
    return cfg;
}

} // namespace

int main(int argc, char** argv) {
    CliConfig cfg;
    try {
        cfg = parse_args(argc, argv);
    } catch (const std::exception& e) {
        std::cerr << "Argument error: " << e.what() << "\n";
        return 1;
    }

    if (cfg.mode == "estimate") {
        print_runtime_estimate();
        return 0;
    }

    const bench::EnvCheckResult env_check = bench::check_benchmark_env();
    const bool is_full_sweep = !cfg.quick && cfg.mode != "single" && cfg.mode != "estimate";
    if (is_full_sweep && !env_check.ok && !cfg.force_env) {
        std::cerr << "[ENV_GUARD] Refusing to run full sweep under invalid measurement environment:\n";
        for (const auto& r : env_check.reasons) {
            std::cerr << "  - " << r << "\n";
        }
        std::cerr << "Re-apply governor=performance and perf_event_paranoid<=1, or pass --force-env to mark results INVALID.\n";
        return 2;
    }

    std::ofstream file_out;
    std::ostream* out = &std::cout;
    if (!cfg.out_csv.empty()) {
        file_out.open(cfg.out_csv);
        if (!file_out.is_open()) {
            std::cerr << "Failed to open output CSV: " << cfg.out_csv << "\n";
            return 1;
        }
        out = &file_out;
    }

    std::string meta_path = cfg.meta_out;
    if (meta_path.empty() && !cfg.out_csv.empty()) {
        meta_path = cfg.out_csv + ".meta.json";
    }

    if (cfg.legacy) {
        const int rc = run_legacy_mode(cfg, *out);
        if (rc == 0 && !meta_path.empty()) {
            bench::write_metadata_json(
                meta_path, "legacy", cfg.raw_cli, bench::calibrate_timer_overhead_ns(),
                {"OOP_Polymorphic", "OOP_Encapsulated", "OOP_HotColdSplit", "ECS_EnTT"},
                0u, {}, {}, nullptr, &env_check
            );
        }
        return rc;
    }

    if (cfg.mode == "pmu_roi") {
        const int rc = run_pmu_roi_suite(cfg, *out);
        if (rc == 0 && !meta_path.empty()) {
            bench::write_metadata_json(
                meta_path, "pmu_roi", cfg.raw_cli, bench::calibrate_timer_overhead_ns(),
                {"OOP_Polymorphic", "OOP_Encapsulated", "Manual_SoA_HotCold", "ECS_EnTT"},
                0u, {}, {}, nullptr, &env_check
            );
        }
        return rc;
    }

    RunContext ctx;
    ctx.timer_overhead_ns = bench::calibrate_timer_overhead_ns();
    ctx.env_valid = env_check.ok;
    if (cfg.cold_cache || cfg.mode == "cold") {
        ctx.flusher = std::make_unique<bench::ColdCacheFlusher>(64ULL * 1024ULL * 1024ULL);
    }

    if (cfg.mode == "trace_scale") {  // writes its own, longer header
        try {
            return run_trace_scale(cfg, ctx, *out, meta_path, env_check);
        } catch (const std::exception& e) {
            std::cerr << "trace_scale: " << e.what() << "\n";
            return 1;
        }
    }

    *out << kHardenedHeader;

    if (cfg.mode == "trace_replay") {
        try {
            return run_trace_replay(cfg, ctx, *out, meta_path, env_check);
        } catch (const std::exception& e) {
            std::cerr << "trace_replay: " << e.what() << "\n";
            return 1;
        }
    }

    const std::vector<std::string> main_pipes =
        cfg.pipelines_arg.empty() ? default_main_pipelines() : split_csv_arg(cfg.pipelines_arg);

    std::vector<bench::IdMappingMode> mappings;
    if (cfg.mapping_arg == "both") mappings = {bench::IdMappingMode::Dense, bench::IdMappingMode::Sparse};
    else if (cfg.mapping_arg == "sparse") mappings = {bench::IdMappingMode::Sparse};
    else mappings = {bench::IdMappingMode::Dense};

    if (cfg.mode == "single") {
        const auto tbl = bench::SignalTable::make_synthetic(cfg.single_sensors, mappings.front(), 42ULL);
        std::string wl = cfg.single_workload;
        if (wl == "ingest") wl = "ingest_only";
        else if (wl == "fusion") wl = "fusion_tick_only";
        else if (wl == "branch") wl = "branch_heavy";
        else if (wl == "hybrid") wl = "hybrid_cycle";

        const uint32_t samp = cfg.quick ? 500u : cfg.tail_samples;
        run_lookup_and_pipelines_for_cell(
            cfg, ctx, *out, tbl, cfg.single_frames, cfg.traffic_arg,
            {wl}, {cfg.single_pipe}, samp, false, cfg.cold_cache
        );
    } else if (cfg.mode == "regime" || cfg.mode == "all") {
        const std::vector<uint32_t> ns = cfg.quick
            ? std::vector<uint32_t>{100, 1000, 10000, 50000, 250000}
            : std::vector<uint32_t>{100, 500, 1000, 2500, 5000, 10000, 25000, 50000, 100000, 250000};
        const std::vector<uint32_t> fs = cfg.quick
            ? std::vector<uint32_t>{100, 1000, 5000}
            : std::vector<uint32_t>{50, 250, 1000, 2500, 5000};
        const uint32_t reg_samples = cfg.quick ? 200u : cfg.regime_samples;

        for (uint32_t n : ns) {
            const auto tbl = bench::SignalTable::make_synthetic(n, bench::IdMappingMode::Dense, 42ULL);
            for (uint32_t f : fs) {
                run_lookup_and_pipelines_for_cell(
                    cfg, ctx, *out, tbl, f, "periodic",
                    {"ingest_only", "fusion_tick_only", "hybrid_cycle"},
                    main_pipes, reg_samples, true, cfg.cold_cache
                );
            }
        }
    }

    if (cfg.mode == "tail" || cfg.mode == "all") {
        // Explicit selected N x F cells for unbatched >=10k-sample tail metrics:
        // 1) (N=1000, F=100, dense, periodic): single CAN bus (100 Hz/ch, L1/L2)
        // 2) (N=10000, F=1000, dense, periodic): mid-scale L3-resident
        // 3) (N=10000, F=natural=3100, dense, natural): multi-rate periodic traffic
        // 4) (N=50000, F=1000, sparse, periodic): sparse-ID L3 boundary
        // 5) (N=250000, F=1000, dense, periodic): L3-spilling tail regime (ingest, fusion, hybrid)
        struct TailCell {
            uint32_t             n;
            uint32_t             f;
            bench::IdMappingMode map;
            std::string          traffic;
            std::vector<std::string> wls;
        };
        std::vector<TailCell> cells;
        if (cfg.quick) {
            cells = {
                {1000u, 100u, bench::IdMappingMode::Dense, "periodic", {"ingest_only", "fusion_tick_only", "hybrid_cycle", "branch_heavy"}},
                {10000u, 0u, bench::IdMappingMode::Dense, "natural", {"ingest_only", "fusion_tick_only", "hybrid_cycle", "branch_heavy"}},
                {50000u, 1000u, bench::IdMappingMode::Sparse, "periodic", {"ingest_only", "hybrid_cycle"}}
            };
        } else {
            cells = {
                {1000u, 100u, bench::IdMappingMode::Dense, "periodic", {"ingest_only", "fusion_tick_only", "hybrid_cycle", "branch_heavy"}},
                {10000u, 1000u, bench::IdMappingMode::Dense, "periodic", {"ingest_only", "fusion_tick_only", "hybrid_cycle", "branch_heavy"}},
                {10000u, 0u, bench::IdMappingMode::Dense, "natural", {"ingest_only", "fusion_tick_only", "hybrid_cycle", "branch_heavy"}},
                {50000u, 1000u, bench::IdMappingMode::Sparse, "periodic", {"ingest_only", "hybrid_cycle"}},
                {250000u, 1000u, bench::IdMappingMode::Dense, "periodic", {"ingest_only", "fusion_tick_only", "hybrid_cycle"}}
            };
        }
        const uint32_t samp = cfg.quick ? 200u : cfg.tail_samples;
        for (const auto& cell : cells) {
            const auto tbl = bench::SignalTable::make_synthetic(cell.n, cell.map, 42ULL);
            run_lookup_and_pipelines_for_cell(
                cfg, ctx, *out, tbl, cell.f, cell.traffic,
                cell.wls, main_pipes, samp, false, cfg.cold_cache
            );
        }
    }

    if (cfg.mode == "branch" || cfg.mode == "all") {
        const std::vector<std::string> branch_pipes =
            cfg.pipelines_arg.empty() ? all_core_and_rawpages_pipelines() : main_pipes;
        const std::vector<uint32_t> ns = cfg.quick
            ? std::vector<uint32_t>{1000, 50000, 250000}
            : std::vector<uint32_t>{1000, 10000, 50000, 100000, 250000};
        const uint32_t samp = cfg.quick ? 200u : 1000u;
        for (uint32_t n : ns) {
            const auto tbl = bench::SignalTable::make_synthetic(n, mappings.front(), 42ULL);
            run_lookup_and_pipelines_for_cell(
                cfg, ctx, *out, tbl, 5000u, cfg.traffic_arg,
                {"branch_heavy"}, branch_pipes, samp, false, cfg.cold_cache
            );
        }
    }

    if (cfg.mode == "churn" || cfg.mode == "churn_low" || cfg.mode == "all") {
        const std::vector<uint32_t> ns = cfg.quick
            ? std::vector<uint32_t>{25000}
            : std::vector<uint32_t>{25000, 250000};
        std::vector<uint32_t> densities;
        std::vector<uint32_t> rates;
        if (cfg.quick) {
            densities = {1, 50};
            rates     = {1, 50};
        } else if (cfg.mode == "churn_low") {
            densities = {1, 5};
            rates     = {1, 5};
        } else {
            densities = {1, 10, 50};
            rates     = {1, 10, 50};
        }
        const uint32_t samp = cfg.quick ? 200u : 1000u;
        if (run_churn_matrix(cfg, ctx, *out, ns, densities, rates, samp) != 0) {
            return 1;
        }
    }

    if (cfg.mode == "bridge") {
        const std::vector<uint32_t> ns = {100u, 1000u, 10000u, 25000u, 50000u, 100000u, 250000u};
        const uint32_t samp = cfg.quick ? 200u : cfg.regime_samples;
        for (uint32_t n : ns) {
            const auto tbl = bench::SignalTable::make_synthetic(n, bench::IdMappingMode::Dense, 42ULL);
            run_lookup_and_pipelines_for_cell(
                cfg, ctx, *out, tbl, 20000u, "periodic",
                {"ingest_only", "fusion_tick_only", "hybrid_cycle"},
                main_pipes, samp, false, false
            );
        }
    }

    if (cfg.mode == "headroom") {
        const std::vector<std::string> hpipes =
            cfg.pipelines_arg.empty() ? all_core_and_rawpages_pipelines() : main_pipes;
        const std::vector<uint32_t> fs = {100u, 1000u, 5000u};
        const uint32_t probe_samp = cfg.quick ? 200u : 1000u;
        const uint32_t conf_samp  = cfg.quick ? 500u : cfg.tail_samples;
        const double   budget_ns  = 10'000'000.0 * (cfg.headroom_pct / 100.0);
        constexpr uint32_t kMaxN  = 5'000'000u;
        constexpr uint64_t kTimeoutNs = 1'000'000ULL;

        auto eval_headroom = [&](const std::string& pname, uint32_t n, uint32_t f, uint32_t samp, double& est_p99_ns) {
            const auto tbl = bench::SignalTable::make_synthetic(n, bench::IdMappingMode::Dense, 42ULL);
            const auto rb  = build_rotating_batches(tbl, f, 16u, 42ULL + cfg.run_id);
            const uint32_t ring = static_cast<uint32_t>(rb.ticks.size());
            auto pipe = bench::make_pipeline_by_name(pname);
            pipe->init_with_table(tbl);
            pipe->process_batch(rb.prime);
            ctx.last_signal_table_bytes = static_cast<uint32_t>(tbl.lookup_table_bytes());
            record_footprint_once(ctx, *pipe);

            bench::MeasureOptions opts{};
            opts.warmup_iters      = std::min<uint32_t>(20u, samp / 10u + 1u);
            opts.samples           = samp;
            opts.allow_batching    = false;
            opts.timer_overhead_ns = ctx.timer_overhead_ns;
            opts.read_allocs       = &read_global_allocs;

            // measure_workload only populates st.p99_ns when samples >= 10000;
            // during fast probing (samp < 10000) compute quantile directly as well.
            std::vector<double> raw;
            raw.reserve(samp);
            for (uint32_t w = 0; w < opts.warmup_iters; ++w) {
                const auto& b = rb.ticks[w % ring];
                pipe->process_batch(b);
                const uint64_t now_ns = b.empty() ? 2'000'000'000ULL : (b.back().timestamp_ns + 500'000ULL);
                pipe->run_fusion_tick(now_ns, kTimeoutNs);
            }
            struct rusage ru_b{}, ru_a{};
            getrusage(RUSAGE_SELF, &ru_b);
            const uint64_t a0 = read_global_allocs();
            for (uint32_t s = 0; s < samp; ++s) {
                const auto& b = rb.ticks[s % ring];
                const uint64_t now_ns = b.empty() ? 2'000'000'000ULL : (b.back().timestamp_ns + 500'000ULL);
                const auto t0 = std::chrono::steady_clock::now();
                pipe->process_batch(b);
                pipe->run_fusion_tick(now_ns, kTimeoutNs);
                bench::clobber_memory();
                const auto t1 = std::chrono::steady_clock::now();
                const double ns = static_cast<double>(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count()
                );
                raw.push_back(std::max(0.0, ns - ctx.timer_overhead_ns));
            }
            const uint64_t a1 = read_global_allocs();
            getrusage(RUSAGE_SELF, &ru_a);
            g_sink_f = pipe->get_fused_value(n - 1);

            std::vector<double> sorted = raw;
            std::sort(sorted.begin(), sorted.end());
            std::size_t q99_idx = static_cast<std::size_t>(0.99 * static_cast<double>(sorted.size()));
            if (q99_idx >= sorted.size()) q99_idx = sorted.size() - 1;
            est_p99_ns = sorted[q99_idx];

            return std::make_pair(summarize_raw_samples(raw, a1 - a0, ru_b, ru_a), std::move(pipe));
        };

        for (uint32_t f : fs) {
            std::vector<std::string> ordered = hpipes;
            maybe_shuffle_pipelines(ordered, cfg.order_seed ? (cfg.order_seed + f) : 0ULL);
            if (ctx.recorded_pipeline_order.empty()) ctx.recorded_pipeline_order = ordered;

            for (const auto& pname : ordered) {
                const std::vector<uint32_t> brackets = {
                    50'000u, 100'000u, 150'000u, 200'000u, 250'000u,
                    400'000u, 600'000u, 900'000u, 1'250'000u, 1'600'000u,
                    2'000'000u, 2'600'000u, 3'400'000u, 4'200'000u, kMaxN
                };
                uint32_t lo_n = 10'000u;
                uint32_t hi_n = kMaxN;
                bool found_fail = false;
                double dummy_p99 = 0.0;
                for (uint32_t bn : brackets) {
                    eval_headroom(pname, bn, f, probe_samp, dummy_p99);
                    if (dummy_p99 <= budget_ns) {
                        lo_n = bn;
                    } else {
                        hi_n = bn;
                        found_fail = true;
                        break;
                    }
                }
                if (found_fail) {
                    const uint32_t step_tol = (hi_n <= 300'000u) ? 5'000u : 25'000u;
                    const uint32_t round_unit = (hi_n <= 300'000u) ? 5'000u : 25'000u;
                    while (hi_n > lo_n + step_tol) {
                        uint32_t mid = lo_n + (hi_n - lo_n) / 2u;
                        mid = ((mid + round_unit / 2u) / round_unit) * round_unit;
                        if (mid <= lo_n) mid = lo_n + step_tol;
                        if (mid >= hi_n) break;
                        eval_headroom(pname, mid, f, probe_samp, dummy_p99);
                        if (dummy_p99 <= budget_ns) lo_n = mid;
                        else hi_n = mid;
                    }
                } else {
                    lo_n = kMaxN;
                    hi_n = kMaxN;
                }

                // Final high-sample unbatched confirmation on boundary pair (lo_n, hi_n)
                const uint32_t adj_step = (lo_n <= 300'000u) ? 5'000u : 25'000u;
                auto [st_lo, pipe_lo] = eval_headroom(pname, lo_n, f, conf_samp, dummy_p99);
                for (int tries = 0; tries < 2 && dummy_p99 > budget_ns && lo_n > adj_step; ++tries) {
                    hi_n = lo_n;
                    lo_n -= adj_step;
                    std::tie(st_lo, pipe_lo) = eval_headroom(pname, lo_n, f, conf_samp, dummy_p99);
                }
                write_csv_row(
                    *out, cfg.run_id, ctx.env_valid, pipe_lo->name(), pipe_lo->display_name(),
                    "hybrid_cycle", "headroom_lo", bench::IdMappingMode::Dense, "periodic",
                    lo_n, f, 1.0, 0, 0, false, st_lo, 0
                );
                if (hi_n != lo_n) {
                    auto [st_hi, pipe_hi] = eval_headroom(pname, hi_n, f, conf_samp, dummy_p99);
                    write_csv_row(
                        *out, cfg.run_id, ctx.env_valid, pipe_hi->name(), pipe_hi->display_name(),
                        "hybrid_cycle", "headroom_hi", bench::IdMappingMode::Dense, "periodic",
                        hi_n, f, 1.0, 0, 0, false, st_hi, 0
                    );
                }
            }
        }
    }

    if (cfg.mode == "hybrid_breakdown") {
        const uint32_t n = 250'000u;
        const uint32_t f = 20'000u;
        const uint32_t samp = cfg.quick ? 200u : 1000u;
        const auto tbl = bench::SignalTable::make_synthetic(n, bench::IdMappingMode::Dense, 42ULL);
        const auto rb  = build_rotating_batches(tbl, f, 16u, 42ULL + cfg.run_id);
        const uint32_t ring = static_cast<uint32_t>(rb.ticks.size());
        constexpr uint64_t kTimeoutNs = 1'000'000ULL;
        ctx.last_signal_table_bytes = static_cast<uint32_t>(tbl.lookup_table_bytes());

        std::vector<std::string> ordered = cfg.pipelines_arg.empty() ? main_pipes : split_csv_arg(cfg.pipelines_arg);
        maybe_shuffle_pipelines(ordered, cfg.order_seed ? (cfg.order_seed + n + f) : 0ULL);
        if (ctx.recorded_pipeline_order.empty()) ctx.recorded_pipeline_order = ordered;

        for (const auto& pname : ordered) {
            // Standalone ingest, fusion, and hybrid via standard helper
            run_lookup_and_pipelines_for_cell(
                cfg, ctx, *out, tbl, f, "periodic",
                {"ingest_only", "fusion_tick_only", "hybrid_cycle"},
                {pname}, samp, false, false
            );

            // Split-timed stages INSIDE a single hybrid_cycle tick loop
            auto pipe = bench::make_pipeline_by_name(pname);
            pipe->init_with_table(tbl);
            pipe->process_batch(rb.prime);
            const double active_frac = compute_active_fraction(*pipe, n);

            const uint32_t warmup = std::min<uint32_t>(20u, samp / 10u + 1u);
            for (uint32_t w = 0; w < warmup; ++w) {
                const auto& b = rb.ticks[w % ring];
                pipe->process_batch(b);
                const uint64_t now_ns = b.empty() ? 2'000'000'000ULL : (b.back().timestamp_ns + 500'000ULL);
                pipe->run_fusion_tick(now_ns, kTimeoutNs);
            }

            std::vector<double> ingest_ns, fusion_ns, total_ns;
            ingest_ns.reserve(samp);
            fusion_ns.reserve(samp);
            total_ns.reserve(samp);

            struct rusage ru_b{}, ru_a{};
            getrusage(RUSAGE_SELF, &ru_b);
            const uint64_t a0 = read_global_allocs();
            for (uint32_t s = 0; s < samp; ++s) {
                const auto& b = rb.ticks[s % ring];
                const uint64_t now_ns = b.empty() ? 2'000'000'000ULL : (b.back().timestamp_ns + 500'000ULL);
                const auto t0 = std::chrono::steady_clock::now();
                pipe->process_batch(b);
                bench::clobber_memory();
                const auto t1 = std::chrono::steady_clock::now();
                pipe->run_fusion_tick(now_ns, kTimeoutNs);
                bench::clobber_memory();
                const auto t2 = std::chrono::steady_clock::now();

                const double d_in  = static_cast<double>(std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
                const double d_fu  = static_cast<double>(std::chrono::duration_cast<std::chrono::nanoseconds>(t2 - t1).count());
                const double d_tot = static_cast<double>(std::chrono::duration_cast<std::chrono::nanoseconds>(t2 - t0).count());
                ingest_ns.push_back(std::max(0.0, d_in - ctx.timer_overhead_ns));
                fusion_ns.push_back(std::max(0.0, d_fu - ctx.timer_overhead_ns));
                total_ns.push_back(std::max(0.0, d_tot - 2.0 * ctx.timer_overhead_ns));
            }
            const uint64_t a1 = read_global_allocs();
            getrusage(RUSAGE_SELF, &ru_a);
            g_sink_f = pipe->get_fused_value(n - 1);

            const uint64_t allocs = a1 - a0;
            write_csv_row(
                *out, cfg.run_id, ctx.env_valid, pipe->name(), pipe->display_name(),
                "hybrid_cycle", "hybrid_ingest", tbl.mode(), "periodic",
                n, f, active_frac, 0, 0, false,
                summarize_raw_samples(ingest_ns, allocs, ru_b, ru_a), 0
            );
            write_csv_row(
                *out, cfg.run_id, ctx.env_valid, pipe->name(), pipe->display_name(),
                "hybrid_cycle", "hybrid_fusion", tbl.mode(), "periodic",
                n, f, active_frac, 0, 0, false,
                summarize_raw_samples(fusion_ns, allocs, ru_b, ru_a), 0
            );
            write_csv_row(
                *out, cfg.run_id, ctx.env_valid, pipe->name(), pipe->display_name(),
                "hybrid_cycle", "hybrid_total", tbl.mode(), "periodic",
                n, f, active_frac, 0, 0, false,
                summarize_raw_samples(total_ns, allocs, ru_b, ru_a), 0
            );
        }
    }

    if (cfg.mode == "heap_bimodality") {
        const uint32_t n = 250'000u;
        const uint32_t f = 1'000u;
        const uint32_t samp = cfg.quick ? 200u : 2000u;
        const auto tbl = bench::SignalTable::make_synthetic(n, bench::IdMappingMode::Dense, 42ULL);
        const std::vector<std::string> hpipes =
            cfg.pipelines_arg.empty() ? std::vector<std::string>{"OOP_Polymorphic", "OOP_Encapsulated"} : main_pipes;

        std::vector<std::string> states;
        if (cfg.heap_state == "aged") states = {"aged"};
        else if (cfg.heap_state == "both") states = {"fresh", "aged"};
        else states = {"fresh"};

        for (const auto& state : states) {
            std::unique_ptr<AgedHeapGuard> guard;
            if (state == "aged") {
                guard = std::make_unique<AgedHeapGuard>(0xA9E0FACE1234ULL + cfg.run_id);
            }
            run_lookup_and_pipelines_for_cell(
                cfg, ctx, *out, tbl, f, "periodic_" + state,
                {"fusion_tick_only"}, hpipes, samp, false, false
            );
        }
    }

    if (cfg.mode == "vehicle_scale") {
        const std::vector<std::string> vpipes =
            cfg.pipelines_arg.empty() ? all_core_and_rawpages_pipelines() : main_pipes;
        const std::vector<uint32_t> ns = {100u, 1000u, 10000u};
        const uint32_t samp = cfg.quick ? 500u : cfg.tail_samples;
        for (uint32_t n : ns) {
            const auto tbl = bench::SignalTable::make_synthetic(n, bench::IdMappingMode::Dense, 42ULL);
            run_lookup_and_pipelines_for_cell(
                cfg, ctx, *out, tbl, 0u, "natural",
                {"ingest_only", "fusion_tick_only", "hybrid_cycle", "branch_heavy"},
                vpipes, samp, false, false
            );
        }
    }

    if (cfg.mode == "cold") {
        const std::vector<uint32_t> ns = cfg.quick
            ? std::vector<uint32_t>{10000, 250000}
            : std::vector<uint32_t>{10000, 50000, 250000};
        const uint32_t samp = cfg.quick ? 100u : 300u;
        for (uint32_t n : ns) {
            const auto tbl = bench::SignalTable::make_synthetic(n, mappings.front(), 42ULL);
            run_lookup_and_pipelines_for_cell(
                cfg, ctx, *out, tbl, 5000u, cfg.traffic_arg,
                {"fusion_tick_only", "branch_heavy"}, main_pipes, samp, false, true
            );
        }
    }

    if (cfg.appendix_2m) {
        const auto tbl = bench::SignalTable::make_synthetic(2'000'000u, bench::IdMappingMode::Dense, 42ULL);
        const uint32_t samp = cfg.quick ? 50u : 200u;
        run_lookup_and_pipelines_for_cell(
            cfg, ctx, *out, tbl, 20'000u, "periodic",
            {"fusion_tick_only", "branch_heavy"},
            all_core_and_rawpages_pipelines(),
            samp, false, cfg.cold_cache
        );
    }

    if (!meta_path.empty()) {
        bench::write_metadata_json(
            meta_path,
            cfg.mode,
            cfg.raw_cli,
            ctx.timer_overhead_ns,
            ctx.recorded_pipeline_order,
            ctx.last_signal_table_bytes,
            ctx.footprints,
            ctx.branch_summaries,
            ctx.has_access_stats ? &ctx.access_stats : nullptr,
            &env_check
        );
    }

    return 0;
}
