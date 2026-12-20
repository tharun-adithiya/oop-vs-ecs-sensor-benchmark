#pragma once

#include "SensorCommon.hpp"
#include "bench/SignalTable.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace bench {

/**
 * @brief Transport-agnostic frame batch source.
 *
 * Implementations must avoid heap allocations in next_batch() once the caller
 * provides a vector with capacity() >= max_frames.
 */
class IFrameSource {
public:
    virtual ~IFrameSource() = default;
    virtual const char* name() const noexcept = 0;
    virtual void reset() = 0;
    virtual std::size_t next_batch(std::vector<CanFrame>& out, uint32_t max_frames) = 0;
};

/**
 * @brief Build a deterministic priming batch emitting exactly one valid frame
 *        for every channel in table (0..N-1) so 100% of channels are initialized
 *        before any timed run.
 */
void build_priming_batch(
    const SignalTable& table,
    std::vector<CanFrame>& out,
    uint64_t timestamp_ns = 900'000'000ULL,
    uint64_t seed = 1337ULL
);

} // namespace bench
