#pragma once

#include "bench/IFrameSource.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace bench {

/**
 * @brief Replays recorded candump log files with exact integer nanosecond timestamps.
 */
class CandumpReplaySource final : public IFrameSource {
public:
    explicit CandumpReplaySource(const std::string& filepath, bool loop = true);

    const char* name() const noexcept override { return "CandumpReplay"; }
    void reset() override { cursor_ = 0; }
    std::size_t next_batch(std::vector<CanFrame>& out, uint32_t max_frames) override;

    std::size_t total_frames() const noexcept { return frames_.size(); }
    const std::vector<CanFrame>& frames() const noexcept { return frames_; }

private:
    std::vector<CanFrame> frames_;
    std::size_t           cursor_ = 0;
    bool                  loop_   = true;
};

} // namespace bench
