#include "bench/ReplicatedTrace.hpp"

#include <algorithm>
#include <numeric>
#include <stdexcept>

namespace bench {

namespace {

uint64_t splitmix64(uint64_t& state) noexcept {
    uint64_t z = (state += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
}

template <typename T>
void shuffle(T* data, std::size_t n, uint64_t& state) noexcept {
    for (std::size_t i = n; i > 1; --i) {
        std::swap(data[i - 1], data[splitmix64(state) % i]);
    }
}

bool time_then_id(const CanFrame& a, const CanFrame& b) noexcept {
    return a.timestamp_ns != b.timestamp_ns ? a.timestamp_ns < b.timestamp_ns : a.can_id < b.can_id;
}

} // namespace

ReplicatedTrace::ReplicatedTrace(const std::string& trace_path, const SignalTable& base, uint32_t copies,
                                 WindowOrder order, uint64_t seed)
    : table_(SignalTable::replicate(base, copies)), order_(order), seed_(seed) {
    // Validates the trace against the table (known IDs, every channel present, time order).
    const TraceReplay checked(trace_path, base);
    const std::vector<CanFrame> frames = load_candump_log(trace_path);
    start_ns_ = frames.front().timestamp_ns;

    const std::size_t windows = checked.ticks_per_pass();
    window_begin_.assign(windows + 1, 0);
    base_ = frames;
    for (auto& frame : base_) {
        const uint64_t since_start = frame.timestamp_ns - start_ns_;
        ++window_begin_[since_start / kTraceWindowNs + 1];
        frame.timestamp_ns = since_start % kTraceWindowNs;
    }
    for (std::size_t w = 0; w < windows; ++w) {
        max_base_window_ = std::max(max_base_window_, window_begin_[w + 1]);
        window_begin_[w + 1] += window_begin_[w];
    }

    // Shifts: copy k gets perm[k mod W]. perm[0] stays 0.
    std::vector<uint32_t> perm(windows);
    std::iota(perm.begin(), perm.end(), 0u);
    uint64_t state = seed_ ^ 0x5348494654ULL;
    shuffle(perm.data() + 1, perm.size() - 1, state);
    shifts_.resize(copies);
    for (uint32_t k = 0; k < copies; ++k) shifts_[k] = perm[k % windows];

    // Priming: per base channel, the frames' windows and positions in time order.
    std::vector<std::vector<std::pair<std::size_t, std::size_t>>> seen(base.size());
    for (std::size_t w = 0; w < windows; ++w) {
        for (std::size_t i = window_begin_[w]; i < window_begin_[w + 1]; ++i) {
            seen[base.lookup(base_[i].can_id)->dense_idx].emplace_back(w, i);
        }
    }
    priming_.resize(static_cast<std::size_t>(base.size()) * copies);
    for (uint32_t k = 0; k < copies; ++k) {
        for (uint32_t channel = 0; channel < base.size(); ++channel) {
            const auto& list = seen[channel];
            auto it = std::lower_bound(list.begin(), list.end(), std::pair<std::size_t, std::size_t>{shifts_[k], 0});
            if (it == list.end()) it = list.begin();
            CanFrame frame = base_[it->second];
            frame.can_id += k * SignalTable::kReplicaIdStride;
            frame.timestamp_ns = start_ns_;
            priming_[static_cast<std::size_t>(k) * base.size() + channel] = frame;
        }
    }
}

double ReplicatedTrace::mean_frames_per_window() const noexcept {
    return static_cast<double>(base_.size()) * copies() / static_cast<double>(windows_per_pass());
}

uint32_t ReplicatedTrace::copies_sharing_shift() const noexcept {
    const auto windows = static_cast<uint32_t>(windows_per_pass());
    if (copies() <= windows) return 0;
    const uint32_t extra = copies() - windows;
    return extra >= windows ? copies() : 2 * extra;
}

void ReplicatedTrace::fill_window(uint64_t content, uint64_t time, std::vector<CanFrame>& out) const {
    out.clear();
    const std::size_t windows = windows_per_pass();
    const uint64_t window_start = start_ns_ + time * kTraceWindowNs;
    for (uint32_t k = 0; k < copies(); ++k) {
        const std::size_t source = (content + shifts_[k]) % windows;
        for (std::size_t i = window_begin_[source]; i < window_begin_[source + 1]; ++i) {
            CanFrame frame = base_[i];
            frame.can_id += k * SignalTable::kReplicaIdStride;
            frame.timestamp_ns += window_start;
            out.push_back(frame);
        }
    }
    if (order_ == WindowOrder::Shuffled) {
        uint64_t state = seed_ ^ (content * 0xd1342543de82ef95ULL);
        shuffle(out.data(), out.size(), state);
    } else if (!std::is_sorted(out.begin(), out.end(), time_then_id)) {
        std::sort(out.begin(), out.end(), time_then_id);
    }
}

AccessPattern measure_access_pattern(const std::vector<CanFrame>& window, const SignalTable& table) {
    AccessPattern p;
    if (window.size() < 2) return p;
    int64_t previous = table.lookup(window.front().can_id)->dense_idx;
    for (std::size_t i = 1; i < window.size(); ++i) {
        const int64_t current = table.lookup(window[i].can_id)->dense_idx;
        if (current > previous) p.ascending_share += 1.0;
        p.mean_index_step += static_cast<double>(current > previous ? current - previous : previous - current);
        previous = current;
    }
    p.ascending_share /= static_cast<double>(window.size() - 1);
    p.mean_index_step /= static_cast<double>(window.size() - 1);
    return p;
}

} // namespace bench
