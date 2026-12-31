#include "bench/TraceReplay.hpp"

#include <algorithm>
#include <bit>
#include <stdexcept>

namespace bench {

TraceReplay::TraceReplay(const std::string& trace_path, const SignalTable& table, uint32_t frames_per_tick)
    : source_(trace_path, true), frames_per_tick_(frames_per_tick) {
    if (source_.total_frames() == 0) {
        throw std::runtime_error("trace has no frames: " + trace_path);
    }
    std::vector<uint8_t> seen(table.size(), 0);
    std::vector<CanFrame> first(table.size());
    uint64_t previous = 0;
    for (const auto& frame : source_.frames()) {
        const SignalEntry* entry = table.lookup(frame.can_id);
        if (!entry) throw std::runtime_error("trace has a CAN ID that is not in the signal table");
        if (frame.dlc < 6) throw std::runtime_error("trace has a frame shorter than 6 bytes");
        if (frame.timestamp_ns < previous) throw std::runtime_error("trace frames are not in time order");
        previous = frame.timestamp_ns;
        if (!seen[entry->dense_idx]) {
            seen[entry->dense_idx] = 1;
            first[entry->dense_idx] = frame;
        }
    }
    if (std::find(seen.begin(), seen.end(), 0) != seen.end()) {
        throw std::runtime_error("a signal in the table has no frame in the trace");
    }
    // Stamped with the start time so that no channel is primed "in the future".
    for (auto& frame : first) frame.timestamp_ns = source_.frames().front().timestamp_ns;
    priming_ = std::move(first);
    max_tick_frames_ = frames_per_tick_ ? frames_per_tick_ : source_.max_window_frames(kTraceWindowNs);
}

std::size_t TraceReplay::ticks_per_pass() const noexcept {
    if (frames_per_tick_ == 0) return source_.window_count(kTraceWindowNs);
    return (source_.total_frames() + frames_per_tick_ - 1) / frames_per_tick_;
}

ReplayPass TraceReplay::make_pass() const {
    ReplayPass pass;
    pass.ticks.resize(ticks_per_pass());
    for (auto& tick : pass.ticks) tick.reserve(max_tick_frames_);
    pass.now_ns.assign(pass.ticks.size(), 0);
    return pass;
}

void TraceReplay::fill_next_pass(ReplayPass& pass) {
    std::size_t remaining = source_.total_frames();
    for (std::size_t i = 0; i < pass.ticks.size(); ++i) {
        if (frames_per_tick_ == 0) {
            source_.next_window(pass.ticks[i], kTraceWindowNs, pass.now_ns[i]);
        } else {
            const auto want = static_cast<uint32_t>(std::min<std::size_t>(frames_per_tick_, remaining));
            source_.next_batch(pass.ticks[i], want);
            remaining -= want;
            pass.now_ns[i] = pass.ticks[i].back().timestamp_ns;
        }
    }
}

PassBranchStats run_pass_with_branch_stats(
    ISensorPipeline& pipe, const ReplayPass& pass, const SignalTable& table,
    std::vector<uint64_t>& last_frame_ns) {
    PassBranchStats out;
    out.signals.resize(table.size());
    out.mean.total_channels = table.size();
    for (std::size_t t = 0; t < pass.ticks.size(); ++t) {
        for (const auto& frame : pass.ticks[t]) {
            last_frame_ns[table.lookup(frame.can_id)->dense_idx] = frame.timestamp_ns;
        }
        run_replay_tick(pipe, pass.ticks[t], pass.now_ns[t]);

        const BranchFractions f = compute_branch_fractions(pipe, table.size());
        out.mean.unprimed_frac += f.unprimed_frac;
        out.mean.high_frac += f.high_frac;
        out.mean.low_frac += f.low_frac;
        out.mean.mid_frac += f.mid_frac;
        out.mean.spike_frac += f.spike_frac;
        out.mean.stale_frac += f.stale_frac;
        for (uint32_t i = 0; i < table.size(); ++i) {
            const uint8_t flags = pipe.get_status_flags(i);
            SignalBranchTicks& s = out.signals[i];
            if (flags & 0x02u) ++s.high;
            else if (flags & 0x04u) ++s.low;
            else ++s.mid;
            if (flags & 0x08u) ++s.spike;
            if (pass.now_ns[t] - last_frame_ns[i] > kTraceFusionTimeoutNs) ++s.older_than_timeout;
        }
    }
    out.ticks = static_cast<uint32_t>(pass.ticks.size());
    const double n = out.ticks ? out.ticks : 1.0;
    out.mean.unprimed_frac /= n;
    out.mean.high_frac /= n;
    out.mean.low_frac /= n;
    out.mean.mid_frac /= n;
    out.mean.spike_frac /= n;
    out.mean.stale_frac /= n;
    return out;
}

uint64_t pipeline_state_hash(const ISensorPipeline& pipe, uint32_t num_sensors) {
    uint64_t h = 1469598103934665603ULL;  // FNV-1a
    auto mix = [&h](uint64_t v) { h = (h ^ v) * 1099511628211ULL; };
    for (uint32_t i = 0; i < num_sensors; ++i) {
        mix(pipe.get_update_count(i));
        mix(pipe.get_status_flags(i));
        mix(std::bit_cast<uint32_t>(pipe.get_filtered_value(i)));
        mix(std::bit_cast<uint32_t>(pipe.get_fused_value(i)));
    }
    return h;
}

} // namespace bench
