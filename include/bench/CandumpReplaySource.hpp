#pragma once

#include "bench/IFrameSource.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace bench {

/// Gap inserted between the last frame of one loop and the first frame of the next.
constexpr uint64_t kReplayLoopGapNs = 10'000'000ULL;

/**
 * @brief Replays recorded candump log files with exact integer nanosecond timestamps.
 *
 * When looping, pass k (k = 0, 1, ...) has k * (duration_ns() + kReplayLoopGapNs)
 * added to every timestamp, so time keeps increasing. Frames must be in time order
 * for next_window. Use either next_batch or next_window between two reset() calls.
 */
class CandumpReplaySource final : public IFrameSource {
public:
    explicit CandumpReplaySource(const std::string& filepath, bool loop = true);

    const char* name() const noexcept override { return "CandumpReplay"; }
    void reset() override { cursor_ = 0; loop_index_ = 0; window_index_ = 0; }
    std::size_t next_batch(std::vector<CanFrame>& out, uint32_t max_frames) override;

    /**
     * @brief Frames of the next window [t0 + i*window_ns, t0 + (i+1)*window_ns) of trace
     *        time, where t0 is the first frame. The batch may be empty.
     * @param window_end_ns end of the window, shifted like the frames in it.
     * @return false when the trace is exhausted and the source does not loop.
     */
    bool next_window(std::vector<CanFrame>& out, uint64_t window_ns, uint64_t& window_end_ns);

    /// Time from the first to the last frame.
    uint64_t duration_ns() const noexcept;
    /// Windows in one pass, counting empty ones.
    std::size_t window_count(uint64_t window_ns) const noexcept;
    /// Largest number of frames any window of one pass holds (for reserving).
    std::size_t max_window_frames(uint64_t window_ns) const noexcept;

    std::size_t total_frames() const noexcept { return frames_.size(); }
    const std::vector<CanFrame>& frames() const noexcept { return frames_; }

private:
    std::vector<CanFrame> frames_;
    std::size_t           cursor_ = 0;
    uint64_t              loop_index_ = 0;
    std::size_t           window_index_ = 0;
    bool                  loop_   = true;
};

} // namespace bench
