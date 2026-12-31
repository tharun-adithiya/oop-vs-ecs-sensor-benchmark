#pragma once

#include "SensorCommon.hpp"
#include "bench/SignalTable.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

namespace bench {

struct BenchStats {
    double   p50_ns        = 0.0;
    double   iqr_ns        = 0.0;
    double   p99_ns        = 0.0;
    double   p999_ns       = 0.0;
    double   jitter_ns     = 0.0;
    uint32_t samples       = 0;
    bool     batched       = false;
    uint32_t batch_k       = 1;
    bool     valid_p99     = false;
    bool     valid_p999    = false;
    uint64_t steady_allocs = 0;
    long     nivcsw        = 0;
    long     nvcsw         = 0;
    long     majflt        = 0;
    long     minflt        = 0;
    bool     noisy_flag    = false;
};

struct BranchFractions {
    uint32_t total_channels = 0;
    double   unprimed_frac  = 0.0; // 0x01
    double   high_frac      = 0.0; // 0x02 (filtered > 450)
    double   low_frac       = 0.0; // 0x04 (filtered < 50)
    double   mid_frac       = 0.0; // !(0x02 | 0x04) && primed
    double   spike_frac     = 0.0; // 0x08
    double   stale_frac     = 0.0; // 0x80
};

struct AccessFreqStats {
    uint32_t min_updates  = 0;
    double   p50_updates  = 0.0;
    double   p95_updates  = 0.0;
    uint32_t max_updates  = 0;
    double   mean_10ms_hz = 0.0;
    double   mean_50ms_hz = 0.0;
    double   mean_100ms_hz = 0.0;
};

struct EnvCheckResult {
    bool                     ok = true;
    std::string              governor;
    std::string              paranoid;
    std::vector<std::string> reasons;
};

struct PipelineFootprint {
    std::string name;
    std::string display_name;
    std::size_t bytes_per_entity      = 0;
    std::size_t working_set_bytes     = 0;
    std::size_t hot_working_set_bytes = 0;
};

class ColdCacheFlusher {
public:
    explicit ColdCacheFlusher(std::size_t bytes = 64ULL * 1024ULL * 1024ULL);
    uint64_t flush() noexcept;
    std::size_t size_bytes() const noexcept { return buf_.size() * sizeof(uint64_t); }

private:
    std::vector<uint64_t> buf_;
};

/// Compiler barrier to prevent loop hoisting / dead-code elimination across batched calls.
inline void clobber_memory() noexcept {
    asm volatile("" : : : "memory");
}

template <typename T>
inline void do_not_optimize(T const& value) noexcept {
    asm volatile("" : : "r,m"(value) : "memory");
}

/// Calibrates median steady_clock::now() overhead in nanoseconds.
double calibrate_timer_overhead_ns();

/// Computes branch-taken fractions from post-tick status_flags (zero kernel changes).
BranchFractions compute_branch_fractions(const ISensorPipeline& pipe, uint32_t num_sensors);

/// Summarizes per-channel update counts across a SignalTable's period buckets.
AccessFreqStats compute_access_freq_stats(
    const ISensorPipeline& pipe,
    const SignalTable& table,
    double total_sim_seconds
);

/// Checks measurement environment preconditions (governor=performance, paranoid<=1).
EnvCheckResult check_benchmark_env();

/// Reads CPU affinity mask of current process (e.g., "3" or "0-11").
std::string current_affinity_mask_string();

/// Extra metadata for trace_replay runs.
struct TraceMetadata {
    std::string trace_path;
    std::string trace_sha256;
    std::string signals_path;
    uint64_t    frame_count       = 0;
    double      duration_s        = 0.0;  // first to last frame
    uint32_t    signal_count      = 0;
    uint64_t    ticks_per_pass    = 0;
    uint32_t    frames_per_tick   = 0;    // 0 = time windows
    uint64_t    window_ns         = 0;
    uint64_t    fusion_timeout_ns = 0;
    uint32_t    warmup_passes     = 0;
    std::string conditions_json;          // trace_scale: JSON array, one object per condition
};

/// Writes extended experiment metadata JSON sidecar.
void write_metadata_json(
    const std::string& json_path,
    const std::string& mode_desc,
    const std::string& cli_args,
    double timer_overhead_ns,
    const std::vector<std::string>& pipeline_order,
    uint32_t signal_table_bytes,
    const std::vector<PipelineFootprint>& footprints,
    const std::vector<std::pair<std::string, BranchFractions>>& branch_summaries,
    const AccessFreqStats* access_stats = nullptr,
    const EnvCheckResult* env_check = nullptr,
    const TraceMetadata* trace = nullptr
);

struct MeasureOptions {
    uint32_t warmup_iters       = 50;
    uint32_t samples            = 1000;
    bool     allow_batching     = true;
    double   timer_overhead_ns  = 20.0;
    double   min_sample_ns      = 4000.0; // target >= 4 us per batched window
    uint32_t max_batch_k        = 512;
    ColdCacheFlusher* flusher   = nullptr;
    uint64_t (*read_allocs)()   = nullptr;
};

/**
 * @brief Measures a workload with optional untimed pre-tick work (e.g. rotating
 *        ingest + cold-cache flush) and optional adaptive batching for sub-us kernels.
 *
 * PreFn signature: void(uint32_t iter_idx)
 * WorkFn signature: void(uint32_t iter_idx)
 */
template <typename PreFn, typename WorkFn>
BenchStats measure_workload(PreFn&& pre_fn, WorkFn&& work_fn, const MeasureOptions& opts);

} // namespace bench

// Template implementation
#include <sys/resource.h>

namespace bench {

template <typename PreFn, typename WorkFn>
BenchStats measure_workload(PreFn&& pre_fn, WorkFn&& work_fn, const MeasureOptions& opts) {
    for (uint32_t w = 0; w < opts.warmup_iters; ++w) {
        pre_fn(w);
        work_fn(w);
        clobber_memory();
    }

    // Pilot timing to determine whether batching is needed (only when allow_batching is true)
    uint32_t batch_k = 1;
    bool batched = false;
    if (opts.allow_batching) {
        constexpr uint32_t kPilot = 16;
        double pilot_total = 0.0;
        for (uint32_t p = 0; p < kPilot; ++p) {
            pre_fn(p);
            const auto t0 = std::chrono::steady_clock::now();
            work_fn(p);
            clobber_memory();
            const auto t1 = std::chrono::steady_clock::now();
            pilot_total += static_cast<double>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count()
            );
        }
        const double pilot_per_iter = pilot_total / static_cast<double>(kPilot);
        const double floor_ns = std::max(500.0, 20.0 * opts.timer_overhead_ns);
        if (pilot_per_iter < floor_ns) {
            const double est = std::max(1.0, pilot_per_iter);
            const uint32_t needed = static_cast<uint32_t>(opts.min_sample_ns / est);
            batch_k = std::clamp(needed, 2u, opts.max_batch_k);
            batched = true;
        }
    }

    std::vector<double> samples_ns;
    samples_ns.reserve(opts.samples);

    const auto wall_t0 = std::chrono::steady_clock::now();
    struct rusage ru_before{};
    struct rusage ru_after{};
    getrusage(RUSAGE_SELF, &ru_before);

    const uint64_t allocs_before = opts.read_allocs ? opts.read_allocs() : 0ULL;

    uint32_t global_iter = opts.warmup_iters;
    for (uint32_t s = 0; s < opts.samples; ++s) {
        if (!batched) {
            pre_fn(global_iter);
            if (opts.flusher) {
                do_not_optimize(opts.flusher->flush());
            }
            const auto t0 = std::chrono::steady_clock::now();
            work_fn(global_iter);
            clobber_memory();
            const auto t1 = std::chrono::steady_clock::now();
            samples_ns.push_back(static_cast<double>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count()
            ));
            ++global_iter;
        } else {
            // Note: pre_fn runs before the batch window so rotating inputs are ready;
            // each batched invocation uses a distinct iteration index to prevent hoisting.
            pre_fn(global_iter);
            if (opts.flusher) {
                do_not_optimize(opts.flusher->flush());
            }
            const auto t0 = std::chrono::steady_clock::now();
            for (uint32_t k = 0; k < batch_k; ++k) {
                work_fn(global_iter + k);
                clobber_memory();
            }
            const auto t1 = std::chrono::steady_clock::now();
            const double total_ns = static_cast<double>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count()
            );
            samples_ns.push_back(total_ns / static_cast<double>(batch_k));
            global_iter += batch_k;
        }
    }

    const uint64_t allocs_after = opts.read_allocs ? opts.read_allocs() : 0ULL;
    getrusage(RUSAGE_SELF, &ru_after);
    const double wall_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - wall_t0).count();

    std::sort(samples_ns.begin(), samples_ns.end());
    const std::size_t n = samples_ns.size();

    auto pct = [&](double q) -> double {
        if (n == 0) return 0.0;
        std::size_t idx = static_cast<std::size_t>(static_cast<double>(n) * q);
        if (idx >= n) idx = n - 1;
        return samples_ns[idx];
    };

    BenchStats st{};
    st.samples       = opts.samples;
    st.batched       = batched;
    st.batch_k       = batch_k;
    st.p50_ns        = pct(0.50);
    st.iqr_ns        = pct(0.75) - pct(0.25);
    st.valid_p99     = (!batched && opts.samples >= 10'000u);
    st.valid_p999    = (!batched && opts.samples >= 100'000u);
    st.p99_ns        = st.valid_p99 ? pct(0.99) : 0.0;
    st.p999_ns       = st.valid_p999 ? pct(0.999) : 0.0;
    st.jitter_ns     = st.valid_p99 ? (st.p99_ns - st.p50_ns) : 0.0;
    st.steady_allocs = allocs_after - allocs_before;
    st.nivcsw        = ru_after.ru_nivcsw - ru_before.ru_nivcsw;
    st.nvcsw         = ru_after.ru_nvcsw - ru_before.ru_nvcsw;
    st.majflt        = ru_after.ru_majflt - ru_before.ru_majflt;
    st.minflt        = ru_after.ru_minflt - ru_before.ru_minflt;
    // Flag noisy runs (major page faults or > 50 involuntary preemptions/sec), never drop them
    const long max_expected_nivcsw = std::max<long>(5L, static_cast<long>(wall_s * 50.0));
    st.noisy_flag    = (st.majflt > 0) || (st.nivcsw > max_expected_nivcsw);
    return st;
}

} // namespace bench
