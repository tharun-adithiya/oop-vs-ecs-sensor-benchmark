#pragma once

#include "bench/IFrameSource.hpp"
#include "bench/SignalTable.hpp"

#include <cstdint>
#include <vector>

namespace bench {

/**
 * @brief Generates realistic periodic multi-rate CAN traffic (10/20/100 Hz)
 *        or legacy uniform random traffic from a SignalTable.
 *
 * Precomputes a rate-weighted slot schedule on construction so next_batch()
 * performs zero heap allocations and advances state continuously across ticks.
 */
class SyntheticSource final : public IFrameSource {
public:
    SyntheticSource(
        const SignalTable& table,
        bool legacy_uniform = false,
        uint64_t seed = 42ULL,
        uint64_t tick_dt_ns = 10'000'000ULL
    );

    const char* name() const noexcept override {
        return legacy_uniform_ ? "SyntheticLegacyUniform" : "SyntheticPeriodic";
    }

    void reset() override;
    std::size_t next_batch(std::vector<CanFrame>& out, uint32_t max_frames) override;

    uint64_t current_time_ns() const noexcept { return current_ns_; }
    uint32_t tick_index() const noexcept { return tick_idx_; }

    /// Implied per-channel update rate in Hz for a 10 ms tick (F * 100 / N).
    static double implied_channel_hz(uint32_t frames_per_tick, uint32_t num_channels) noexcept {
        if (num_channels == 0) return 0.0;
        return static_cast<double>(frames_per_tick) * 100.0 / static_cast<double>(num_channels);
    }

    /// Natural-rate frames per 10 ms tick derived directly from SignalTable periods.
    static uint32_t natural_frames_per_tick(const SignalTable& table) noexcept;

private:
    const SignalTable*    table_;
    bool                  legacy_uniform_;
    uint64_t              seed_;
    uint64_t              tick_dt_ns_;
    uint64_t              current_ns_ = 1'000'000'000ULL;
    uint32_t              tick_idx_   = 0;
    std::size_t           cursor_     = 0;
    uint64_t              rng_state_  = 0;
    std::vector<uint32_t> schedule_; // indices into table_->entries(), weighted by rate
};

} // namespace bench
