#pragma once

// Lazy replication of a recorded trace to R copies of its signal set. The copies are
// multiplexed, not simulated: copy k replays the same trace, shifted by whole windows.

#include "bench/SignalTable.hpp"
#include "bench/TraceReplay.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace bench {

enum class WindowOrder {
    Shuffled,    // seeded random order inside each window
    SortedById   // by CAN ID (a window shares one timestamp): best-case sequential scan
};

inline const char* to_string(WindowOrder order) noexcept {
    return order == WindowOrder::Shuffled ? "shuffled" : "sorted_by_id";
}

/// Order in which consecutive frames of a window reach the channels.
struct AccessPattern {
    double ascending_share = 0.0;  // consecutive pairs with a higher dense index
    double mean_index_step = 0.0;  // mean |difference in dense index|
};

class ReplicatedTrace {
public:
    /// base is the table of the trace; table() is SignalTable::replicate(base, copies).
    ReplicatedTrace(const std::string& trace_path, const SignalTable& base, uint32_t copies,
                    WindowOrder order, uint64_t seed = 42ULL);

    const SignalTable& table() const noexcept { return table_; }
    uint32_t copies() const noexcept { return static_cast<uint32_t>(shifts_.size()); }
    WindowOrder order() const noexcept { return order_; }

    /// Windows in one pass over the trace.
    std::size_t windows_per_pass() const noexcept { return window_begin_.size() - 1; }
    double mean_frames_per_window() const noexcept;
    /// Upper bound for one replicated window, for reserving.
    std::size_t max_window_frames() const noexcept { return max_base_window_ * shifts_.size(); }

    /// Window shift of copy k: a seeded permutation of the window indices, shift 0 = 0.
    uint32_t shift(uint32_t copy) const noexcept { return shifts_[copy]; }
    /// Copies whose shift is also used by another copy (only when copies > windows).
    uint32_t copies_sharing_shift() const noexcept;

    /// First frame each channel will see, stamped with the start time.
    const std::vector<CanFrame>& priming() const noexcept { return priming_; }

    /// Fills window 'index' (counting on across passes). Depends only on index, and does
    /// not allocate if out.capacity() >= max_window_frames().
    void fill_window(uint64_t index, std::vector<CanFrame>& out) const { fill_window(index, index, out); }
    /// Frames of content window 'content', stamped as window 'time' of the run.
    void fill_window(uint64_t content, uint64_t time, std::vector<CanFrame>& out) const;
    uint64_t window_end_ns(uint64_t index) const noexcept { return start_ns_ + (index + 1) * kTraceWindowNs; }

private:
    SignalTable                  table_;
    WindowOrder                  order_;
    uint64_t                     seed_;
    uint64_t                     start_ns_ = 0;
    std::size_t                  max_base_window_ = 0;
    std::vector<CanFrame>        base_;          // timestamps = offset inside the window
    std::vector<std::size_t>     window_begin_;  // windows + 1 offsets into base_
    std::vector<uint32_t>        shifts_;
    std::vector<CanFrame>        priming_;
};

/// Frames that the table does not know, or that map outside 0..channels-1.
struct LookupCheck {
    uint64_t misses       = 0;
    uint64_t out_of_range = 0;
};

inline void check_lookups(const std::vector<CanFrame>& frames, const SignalTable& table, uint32_t channels,
                          LookupCheck& check) noexcept {
    for (const auto& frame : frames) {
        const SignalEntry* entry = table.lookup(frame.can_id);
        if (!entry) ++check.misses;
        else if (entry->dense_idx >= channels) ++check.out_of_range;
    }
}

AccessPattern measure_access_pattern(const std::vector<CanFrame>& window, const SignalTable& table);

} // namespace bench
