#include "bench/Verification.hpp"

#include <cmath>
#include <iostream>

namespace bench {

bool verify_equivalence(
    ISensorPipeline& baseline,
    ISensorPipeline& candidate,
    uint32_t num_sensors,
    const std::vector<CanFrame>& trace,
    std::ostream* err_out
) {
    std::ostream& err = err_out ? *err_out : std::cerr;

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

    const uint64_t base_chk = baseline.run_churn_tick(20, 7);
    const uint64_t cand_chk = candidate.run_churn_tick(20, 7);
    if (base_chk != cand_chk) {
        err << "[FAIL] Churn checksum mismatch: " << base_chk << " vs " << cand_chk << "\n";
        return false;
    }

    for (uint32_t i = 0; i < num_sensors; ++i) {
        if (baseline.get_update_count(i) != candidate.get_update_count(i) ||
            baseline.get_status_flags(i) != candidate.get_status_flags(i) ||
            std::fabs(baseline.get_filtered_value(i) - candidate.get_filtered_value(i)) > 1e-6f ||
            std::fabs(baseline.get_fused_value(i) - candidate.get_fused_value(i)) > 1e-6f) {
            err << "[FAIL] State mismatch at sensor " << i << "\n";
            return false;
        }
    }
    return true;
}

} // namespace bench
