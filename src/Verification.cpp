#include "bench/Verification.hpp"

#include <cmath>
#include <iostream>

namespace bench {

namespace {

bool compare_pipeline_states(
    const ISensorPipeline& baseline,
    const ISensorPipeline& candidate,
    uint32_t num_sensors,
    std::ostream& err
) {
    for (uint32_t i = 0; i < num_sensors; ++i) {
        if (baseline.get_update_count(i) != candidate.get_update_count(i) ||
            baseline.get_status_flags(i) != candidate.get_status_flags(i) ||
            std::fabs(baseline.get_filtered_value(i) - candidate.get_filtered_value(i)) > 1e-6f ||
            std::fabs(baseline.get_fused_value(i) - candidate.get_fused_value(i)) > 1e-6f) {
            err << "[FAIL] State mismatch (" << candidate.name() << " vs " << baseline.name()
                << ") at sensor " << i << "\n";
            return false;
        }
    }
    return true;
}

bool run_common_post_ingest_checks(
    ISensorPipeline& baseline,
    ISensorPipeline& candidate,
    uint32_t num_sensors,
    uint64_t now_ns,
    std::ostream& err
) {
    constexpr uint64_t kTimeoutNs = 1'000'000ULL;

    baseline.run_fusion_tick(now_ns, kTimeoutNs);
    candidate.run_fusion_tick(now_ns, kTimeoutNs);

    baseline.run_branch_heavy_tick(now_ns);
    candidate.run_branch_heavy_tick(now_ns);

    const uint64_t base_chk = baseline.run_churn_tick(20, 7);
    const uint64_t cand_chk = candidate.run_churn_tick(20, 7);
    if (base_chk != cand_chk) {
        err << "[FAIL] Legacy churn checksum mismatch (" << candidate.name() << "): "
            << base_chk << " vs " << cand_chk << "\n";
        return false;
    }

    return compare_pipeline_states(baseline, candidate, num_sensors, err);
}

} // namespace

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

    const uint64_t now_ns = trace.empty() ? 2'000'000'000ULL : trace.back().timestamp_ns + 500'000ULL;
    return run_common_post_ingest_checks(baseline, candidate, num_sensors, now_ns, err);
}

bool verify_equivalence_table(
    ISensorPipeline& baseline,
    ISensorPipeline& candidate,
    const SignalTable& table,
    const std::vector<CanFrame>& prime_trace,
    const std::vector<CanFrame>& batch_trace,
    std::ostream* err_out
) {
    std::ostream& err = err_out ? *err_out : std::cerr;
    const uint32_t n = table.size();

    baseline.init_with_table(table);
    candidate.init_with_table(table);

    baseline.process_batch(prime_trace);
    candidate.process_batch(prime_trace);

    baseline.process_batch(batch_trace);
    candidate.process_batch(batch_trace);

    const uint64_t now_ns = batch_trace.empty()
                                ? (prime_trace.empty() ? 2'000'000'000ULL : prime_trace.back().timestamp_ns + 500'000ULL)
                                : batch_trace.back().timestamp_ns + 500'000ULL;

    if (!run_common_post_ingest_checks(baseline, candidate, n, now_ns, err)) {
        return false;
    }

    // Verify separated density-preserving churn across densities & rates
    for (uint32_t density : {1u, 10u, 50u}) {
        baseline.init_churn_state(density, 42ULL);
        candidate.init_churn_state(density, 42ULL);
        if (baseline.churn_consume_phase() != candidate.churn_consume_phase()) {
            err << "[FAIL] Initial churn consume checksum mismatch (" << candidate.name()
                << ", density=" << density << ")\n";
            return false;
        }
        for (uint32_t rate : {1u, 25u, 50u}) {
            for (int t = 0; t < 3; ++t) {
                baseline.churn_toggle_phase(rate);
                candidate.churn_toggle_phase(rate);
                const uint64_t b = baseline.churn_consume_phase();
                const uint64_t c = candidate.churn_consume_phase();
                if (b != c) {
                    err << "[FAIL] Churn toggle/consume checksum mismatch (" << candidate.name()
                        << ", density=" << density << ", rate=" << rate << "): "
                        << b << " vs " << c << "\n";
                    return false;
                }
            }
        }
    }

    return compare_pipeline_states(baseline, candidate, n, err);
}

} // namespace bench
