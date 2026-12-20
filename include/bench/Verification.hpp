#pragma once

#include "SensorCommon.hpp"
#include "bench/SignalTable.hpp"

#include <cstdint>
#include <iosfwd>
#include <vector>

namespace bench {

/**
 * @brief Verify legacy modulo-indexed equivalence between baseline and candidate.
 */
bool verify_equivalence(
    ISensorPipeline& baseline,
    ISensorPipeline& candidate,
    uint32_t num_sensors,
    const std::vector<CanFrame>& trace,
    std::ostream* err_out = nullptr
);

/**
 * @brief Verify SignalTable-based equivalence (ingest, fusion, branch-heavy, and
 *        density-preserving churn toggle+consume across multiple densities/rates).
 */
bool verify_equivalence_table(
    ISensorPipeline& baseline,
    ISensorPipeline& candidate,
    const SignalTable& table,
    const std::vector<CanFrame>& prime_trace,
    const std::vector<CanFrame>& batch_trace,
    std::ostream* err_out = nullptr
);

} // namespace bench
