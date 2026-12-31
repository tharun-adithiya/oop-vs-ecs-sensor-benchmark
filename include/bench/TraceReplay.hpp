#pragma once

// Trace replay shared by sensor_bench --mode trace_replay and the tests.
// One tick = ingest of the tick's frames, fusion tick at its end, branch tick.

#include "bench/CandumpReplaySource.hpp"
#include "bench/Metrics.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace bench {

constexpr uint64_t kTraceWindowNs = 10'000'000ULL;
constexpr uint64_t kTraceFusionTimeoutNs = 250'000'000ULL;

/// One pass over the trace with shifted timestamps, ready for the timed loop.
struct ReplayPass {
    std::vector<std::vector<CanFrame>> ticks;
    std::vector<uint64_t>              now_ns;  // tick end time
};

class TraceReplay {
public:
    /// frames_per_tick = 0 replays 10 ms windows of trace time, otherwise fixed counts
    /// (tick time = timestamp of its last frame). Throws if the trace and the table
    /// disagree: unknown CAN ID, channel without a frame, or frames out of order.
    TraceReplay(const std::string& trace_path, const SignalTable& table, uint32_t frames_per_tick = 0);

    /// The first trace frame of every channel, stamped with the trace start time.
    const std::vector<CanFrame>& priming() const noexcept { return priming_; }

    std::size_t frame_count() const noexcept { return source_.total_frames(); }
    uint64_t duration_ns() const noexcept { return source_.duration_ns(); }
    std::size_t ticks_per_pass() const noexcept;

    /// A buffer big enough that fill_next_pass never allocates.
    ReplayPass make_pass() const;
    /// Fills the next pass (pass 0 after reset, then 1, 2, ...).
    void fill_next_pass(ReplayPass& pass);
    void reset() { source_.reset(); }

private:
    CandumpReplaySource   source_;
    std::vector<CanFrame> priming_;
    uint32_t              frames_per_tick_ = 0;
    std::size_t           max_tick_frames_ = 0;
};

inline void run_replay_tick(ISensorPipeline& pipe, const std::vector<CanFrame>& frames, uint64_t now_ns) {
    pipe.process_batch(frames);
    pipe.run_fusion_tick(now_ns, kTraceFusionTimeoutNs);
    pipe.run_branch_heavy_tick(now_ns);
}

inline void run_replay_pass(ISensorPipeline& pipe, const ReplayPass& pass) {
    for (std::size_t i = 0; i < pass.ticks.size(); ++i) {
        run_replay_tick(pipe, pass.ticks[i], pass.now_ns[i]);
    }
}

/// Ticks of one pass on which a channel was in each branch.
struct SignalBranchTicks {
    uint32_t high = 0, low = 0, mid = 0, spike = 0;
    uint32_t older_than_timeout = 0;  // from frame times, at the fusion tick
};

struct PassBranchStats {
    BranchFractions                mean;     // compute_branch_fractions averaged over ticks
    std::vector<SignalBranchTicks> signals;  // indexed by dense_idx
    uint32_t                       ticks = 0;
};

/// Runs one pass and reads the state after every tick. Not for timed code.
/// last_frame_ns holds each channel's latest frame time and carries across passes.
PassBranchStats run_pass_with_branch_stats(
    ISensorPipeline& pipe, const ReplayPass& pass, const SignalTable& table,
    std::vector<uint64_t>& last_frame_ns);

/// Hash of every channel's observable state, to compare pipelines.
uint64_t pipeline_state_hash(const ISensorPipeline& pipe, uint32_t num_sensors);

} // namespace bench
