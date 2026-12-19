#pragma once

#include "SensorCommon.hpp"

#include <cstdint>
#include <iosfwd>
#include <vector>

namespace bench {

/**
 * @brief Verify that candidate pipeline produces bit-exact/tolerance-equivalent
 *        state and churn checksums compared to baseline for a given CAN trace.
 */
bool verify_equivalence(
    ISensorPipeline& baseline,
    ISensorPipeline& candidate,
    uint32_t num_sensors,
    const std::vector<CanFrame>& trace,
    std::ostream* err_out = nullptr
);

} // namespace bench
