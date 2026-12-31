#include "bench/Metrics.hpp"

#include <sched.h>
#include <sys/utsname.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <stdexcept>

#ifndef BENCH_COMPILER_VERSION
#define BENCH_COMPILER_VERSION "unknown"
#endif
#ifndef BENCH_CMAKE_VERSION
#define BENCH_CMAKE_VERSION "unknown"
#endif
#ifndef BENCH_ENTT_VERSION
#define BENCH_ENTT_VERSION "3.14.0"
#endif
#ifndef BENCH_YAML_CPP_VERSION
#define BENCH_YAML_CPP_VERSION "unknown"
#endif
#ifndef BENCH_BUILD_TYPE
#define BENCH_BUILD_TYPE "Release"
#endif
#ifndef BENCH_CXX_FLAGS
#define BENCH_CXX_FLAGS "unknown"
#endif
#ifndef BENCH_GIT_COMMIT
#define BENCH_GIT_COMMIT "unknown"
#endif

namespace bench {

namespace {

std::string read_trimmed_file(const std::string& path) {
    std::ifstream ifs(path);
    if (!ifs.is_open()) return "unknown";
    std::string line;
    std::getline(ifs, line);
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r' || line.back() == ' ')) {
        line.pop_back();
    }
    return line.empty() ? "unknown" : line;
}

std::string read_cpu_model() {
    std::ifstream ifs("/proc/cpuinfo");
    std::string line;
    while (std::getline(ifs, line)) {
        if (line.rfind("model name", 0) == 0) {
            const auto colon = line.find(':');
            if (colon != std::string::npos) {
                std::size_t start = colon + 1;
                while (start < line.size() && (line[start] == ' ' || line[start] == '\t')) ++start;
                return line.substr(start);
            }
        }
    }
    return "unknown";
}

std::string json_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        if (c == '"') out += "\\\"";
        else if (c == '\\') out += "\\\\";
        else if (c == '\n') out += "\\n";
        else out += c;
    }
    return out;
}

} // namespace

ColdCacheFlusher::ColdCacheFlusher(std::size_t bytes)
    : buf_(bytes / sizeof(uint64_t), 0x9E3779B97F4A7C15ULL) {}

uint64_t ColdCacheFlusher::flush() noexcept {
    // Stride across 64-byte cache lines (8 uint64_t elements per line) to evict L1/L2/L3.
    uint64_t acc = 0;
    const std::size_t n = buf_.size();
    for (std::size_t i = 0; i < n; i += 8) {
        buf_[i] += 1ULL;
        acc ^= buf_[i];
    }
    return acc;
}

double calibrate_timer_overhead_ns() {
    constexpr std::size_t kSamples = 10'000;
    std::vector<double> deltas;
    deltas.reserve(kSamples);

    for (std::size_t i = 0; i < 500; ++i) {
        const auto t0 = std::chrono::steady_clock::now();
        clobber_memory();
        const auto t1 = std::chrono::steady_clock::now();
        do_not_optimize(t1 - t0);
    }

    for (std::size_t i = 0; i < kSamples; ++i) {
        const auto t0 = std::chrono::steady_clock::now();
        clobber_memory();
        const auto t1 = std::chrono::steady_clock::now();
        deltas.push_back(static_cast<double>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count()
        ));
    }
    std::sort(deltas.begin(), deltas.end());
    return deltas[kSamples / 2];
}

BranchFractions compute_branch_fractions(const ISensorPipeline& pipe, uint32_t num_sensors) {
    BranchFractions bf{};
    bf.total_channels = num_sensors;
    if (num_sensors == 0) return bf;

    uint64_t c_unprimed = 0;
    uint64_t c_high     = 0;
    uint64_t c_low      = 0;
    uint64_t c_mid      = 0;
    uint64_t c_spike    = 0;
    uint64_t c_stale    = 0;

    for (uint32_t i = 0; i < num_sensors; ++i) {
        const uint32_t upd   = pipe.get_update_count(i);
        const uint8_t  flags = pipe.get_status_flags(i);
        if (upd == 0u) {
            ++c_unprimed;
            continue;
        }
        if ((flags & 0x02u) != 0u) ++c_high;
        else if ((flags & 0x04u) != 0u) ++c_low;
        else ++c_mid;

        if ((flags & 0x08u) != 0u) ++c_spike;
        if ((flags & 0x80u) != 0u) ++c_stale;
    }

    const double denom = static_cast<double>(num_sensors);
    bf.unprimed_frac = static_cast<double>(c_unprimed) / denom;
    bf.high_frac     = static_cast<double>(c_high) / denom;
    bf.low_frac      = static_cast<double>(c_low) / denom;
    bf.mid_frac      = static_cast<double>(c_mid) / denom;
    bf.spike_frac    = static_cast<double>(c_spike) / denom;
    bf.stale_frac    = static_cast<double>(c_stale) / denom;
    return bf;
}

AccessFreqStats compute_access_freq_stats(
    const ISensorPipeline& pipe,
    const SignalTable& table,
    double total_sim_seconds
) {
    AccessFreqStats af{};
    const auto& entries = table.entries();
    if (entries.empty()) return af;

    std::vector<uint32_t> counts;
    counts.reserve(entries.size());

    uint64_t sum_10 = 0, cnt_10 = 0;
    uint64_t sum_50 = 0, cnt_50 = 0;
    uint64_t sum_100 = 0, cnt_100 = 0;

    for (const auto& e : entries) {
        const uint32_t raw_c = pipe.get_update_count(e.dense_idx);
        const uint32_t c     = (raw_c > 0u) ? (raw_c - 1u) : 0u; // exclude 1 priming update
        counts.push_back(c);
        if (e.period_ms <= 10u) {
            sum_10 += c;
            ++cnt_10;
        } else if (e.period_ms <= 50u) {
            sum_50 += c;
            ++cnt_50;
        } else {
            sum_100 += c;
            ++cnt_100;
        }
    }

    std::sort(counts.begin(), counts.end());
    af.min_updates = counts.front();
    af.max_updates = counts.back();
    af.p50_updates = static_cast<double>(counts[counts.size() / 2]);
    std::size_t p95_idx = static_cast<std::size_t>(static_cast<double>(counts.size()) * 0.95);
    if (p95_idx >= counts.size()) p95_idx = counts.size() - 1;
    af.p95_updates = static_cast<double>(counts[p95_idx]);

    const double sim_s = (total_sim_seconds > 0.0) ? total_sim_seconds : 1.0;
    af.mean_10ms_hz  = cnt_10  ? (static_cast<double>(sum_10)  / static_cast<double>(cnt_10))  / sim_s : 0.0;
    af.mean_50ms_hz  = cnt_50  ? (static_cast<double>(sum_50)  / static_cast<double>(cnt_50))  / sim_s : 0.0;
    af.mean_100ms_hz = cnt_100 ? (static_cast<double>(sum_100) / static_cast<double>(cnt_100)) / sim_s : 0.0;
    return af;
}

EnvCheckResult check_benchmark_env() {
    EnvCheckResult r{};
    r.governor = read_trimmed_file("/sys/devices/system/cpu/cpu3/cpufreq/scaling_governor");
    if (r.governor == "unknown") {
        r.governor = read_trimmed_file("/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor");
    }
    r.paranoid = read_trimmed_file("/proc/sys/kernel/perf_event_paranoid");

    if (r.governor != "performance") {
        r.ok = false;
        r.reasons.push_back("governor=" + r.governor + " (expected performance)");
    }
    try {
        const int p = std::stoi(r.paranoid);
        if (p > 1) {
            r.ok = false;
            r.reasons.push_back("perf_event_paranoid=" + r.paranoid + " (expected <= 1)");
        }
    } catch (...) {
        r.ok = false;
        r.reasons.push_back("perf_event_paranoid=" + r.paranoid + " (unparseable)");
    }
    return r;
}

std::string current_affinity_mask_string() {
    cpu_set_t set;
    CPU_ZERO(&set);
    if (sched_getaffinity(0, sizeof(set), &set) != 0) {
        return "unknown";
    }
    std::ostringstream oss;
    bool first = true;
    for (int cpu = 0; cpu < CPU_SETSIZE; ++cpu) {
        if (CPU_ISSET(cpu, &set)) {
            if (!first) oss << ",";
            oss << cpu;
            first = false;
        }
    }
    return oss.str();
}

void write_metadata_json(
    const std::string& json_path,
    const std::string& mode_desc,
    const std::string& cli_args,
    double timer_overhead_ns,
    const std::vector<std::string>& pipeline_order,
    uint32_t signal_table_bytes,
    const std::vector<PipelineFootprint>& footprints,
    const std::vector<std::pair<std::string, BranchFractions>>& branch_summaries,
    const AccessFreqStats* access_stats,
    const EnvCheckResult* env_check,
    const TraceMetadata* trace
) {
    std::ofstream ofs(json_path);
    if (!ofs.is_open()) {
        throw std::runtime_error("Failed to open metadata JSON path: " + json_path);
    }

    struct utsname uts{};
    uname(&uts);

    const std::string governor = read_trimmed_file("/sys/devices/system/cpu/cpu3/cpufreq/scaling_governor");
    const std::string smt      = read_trimmed_file("/sys/devices/system/cpu/smt/active");
    const std::string boost    = read_trimmed_file("/sys/devices/system/cpu/cpufreq/boost");
    const std::string thp      = read_trimmed_file("/sys/kernel/mm/transparent_hugepage/enabled");
    const std::string paranoid = read_trimmed_file("/proc/sys/kernel/perf_event_paranoid");
    const EnvCheckResult local_env = env_check ? *env_check : check_benchmark_env();

    ofs << std::fixed << std::setprecision(4);
    ofs << "{\n";
    ofs << "  \"mode\": \"" << json_escape(mode_desc) << "\",\n";
    ofs << "  \"env_valid\": " << (local_env.ok ? "true" : "false") << ",\n";
    ofs << "  \"env_guard_reasons\": [";
    for (std::size_t i = 0; i < local_env.reasons.size(); ++i) {
        if (i > 0) ofs << ", ";
        ofs << "\"" << json_escape(local_env.reasons[i]) << "\"";
    }
    ofs << "],\n";
    ofs << "  \"cli_args\": \"" << json_escape(cli_args) << "\",\n";
    ofs << "  \"git_commit\": \"" << json_escape(BENCH_GIT_COMMIT) << "\",\n";
    ofs << "  \"compiler\": \"" << json_escape(BENCH_COMPILER_VERSION) << "\",\n";
    ofs << "  \"cmake_version\": \"" << json_escape(BENCH_CMAKE_VERSION) << "\",\n";
    ofs << "  \"entt_version\": \"" << json_escape(BENCH_ENTT_VERSION) << "\",\n";
    ofs << "  \"yaml_cpp_version\": \"" << json_escape(BENCH_YAML_CPP_VERSION) << "\",\n";
    ofs << "  \"build_type\": \"" << json_escape(BENCH_BUILD_TYPE) << "\",\n";
    ofs << "  \"cxx_flags\": \"" << json_escape(BENCH_CXX_FLAGS) << "\",\n";
    ofs << "  \"kernel_version\": \"" << json_escape(uts.release) << "\",\n";
    ofs << "  \"cpu_model\": \"" << json_escape(read_cpu_model()) << "\",\n";
    ofs << "  \"governor\": \"" << json_escape(governor) << "\",\n";
    ofs << "  \"smt_active\": \"" << json_escape(smt) << "\",\n";
    ofs << "  \"boost\": \"" << json_escape(boost) << "\",\n";
    ofs << "  \"thp_enabled\": \"" << json_escape(thp) << "\",\n";
    ofs << "  \"perf_event_paranoid\": \"" << json_escape(paranoid) << "\",\n";
    ofs << "  \"affinity_mask\": \"" << json_escape(current_affinity_mask_string()) << "\",\n";
    ofs << "  \"timer_overhead_ns\": " << timer_overhead_ns << ",\n";
    ofs << "  \"signal_table_bytes\": " << signal_table_bytes << ",\n";

    ofs << "  \"pipeline_order\": [";
    for (std::size_t i = 0; i < pipeline_order.size(); ++i) {
        if (i > 0) ofs << ", ";
        ofs << "\"" << json_escape(pipeline_order[i]) << "\"";
    }
    ofs << "],\n";

    ofs << "  \"footprints\": [\n";
    for (std::size_t i = 0; i < footprints.size(); ++i) {
        const auto& f = footprints[i];
        ofs << "    {\"name\": \"" << json_escape(f.name)
            << "\", \"display_name\": \"" << json_escape(f.display_name)
            << "\", \"bytes_per_entity\": " << f.bytes_per_entity
            << ", \"working_set_bytes\": " << f.working_set_bytes
            << ", \"hot_working_set_bytes\": " << f.hot_working_set_bytes << "}";
        if (i + 1 < footprints.size()) ofs << ",";
        ofs << "\n";
    }
    ofs << "  ],\n";

    ofs << "  \"branch_taken_fractions\": [\n";
    for (std::size_t i = 0; i < branch_summaries.size(); ++i) {
        const auto& [label, bf] = branch_summaries[i];
        ofs << "    {\"label\": \"" << json_escape(label)
            << "\", \"channels\": " << bf.total_channels
            << ", \"unprimed\": " << bf.unprimed_frac
            << ", \"high_gt450\": " << bf.high_frac
            << ", \"low_lt50\": " << bf.low_frac
            << ", \"mid_50_450\": " << bf.mid_frac
            << ", \"spike_spread_gt180\": " << bf.spike_frac
            << ", \"stale_gt1ms\": " << bf.stale_frac << "}";
        if (i + 1 < branch_summaries.size()) ofs << ",";
        ofs << "\n";
    }
    ofs << "  ]";

    if (trace) {
        ofs << ",\n  \"trace\": {\n";
        ofs << "    \"path\": \"" << json_escape(trace->trace_path) << "\",\n";
        ofs << "    \"sha256\": \"" << json_escape(trace->trace_sha256) << "\",\n";
        ofs << "    \"signal_table\": \"" << json_escape(trace->signals_path) << "\",\n";
        ofs << "    \"frame_count\": " << trace->frame_count << ",\n";
        ofs << "    \"duration_s\": " << trace->duration_s << ",\n";
        ofs << "    \"signal_count\": " << trace->signal_count << ",\n";
        ofs << (trace->frames_per_tick ? "    \"tick_count\": " : "    \"window_count\": ")
            << trace->ticks_per_pass << ",\n";
        ofs << "    \"frames_per_tick\": " << trace->frames_per_tick << ",\n";
        ofs << "    \"window_ns\": " << trace->window_ns << ",\n";
        ofs << "    \"fusion_timeout_ns\": " << trace->fusion_timeout_ns << ",\n";
        ofs << "    \"warmup_passes\": " << trace->warmup_passes;
        if (!trace->conditions_json.empty()) ofs << ",\n    \"conditions\": " << trace->conditions_json;
        ofs << "\n";
        ofs << "  }";
    }

    if (access_stats) {
        ofs << ",\n  \"access_frequency_distribution\": {\n";
        ofs << "    \"min_updates\": " << access_stats->min_updates << ",\n";
        ofs << "    \"p50_updates\": " << access_stats->p50_updates << ",\n";
        ofs << "    \"p95_updates\": " << access_stats->p95_updates << ",\n";
        ofs << "    \"max_updates\": " << access_stats->max_updates << ",\n";
        ofs << "    \"mean_10ms_group_hz\": " << access_stats->mean_10ms_hz << ",\n";
        ofs << "    \"mean_50ms_group_hz\": " << access_stats->mean_50ms_hz << ",\n";
        ofs << "    \"mean_100ms_group_hz\": " << access_stats->mean_100ms_hz << "\n";
        ofs << "  }\n";
    } else {
        ofs << "\n";
    }

    ofs << "}\n";
}

} // namespace bench
