// Time-window batching (including empty windows) and loop time shifting.
#include "bench/CandumpReplaySource.hpp"

#include <cstdio>
#include <fstream>
#include <vector>

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    if (!ok) {
        std::printf("[FAIL] %s\n", what);
        ++failures;
    }
}
}  // namespace

int main() {
    const char* log = "test_trace_window_tmp.candump";
    {
        std::ofstream out(log);
        // Offsets 0, 5, 10, 45, 47 ms: windows 2 and 3 are empty.
        for (const char* t : {"1000.000000", "1000.005000", "1000.010000", "1000.045000", "1000.047000"}) {
            out << '(' << t << ") vcan0 100#0100000000000000\n";
        }
    }
    constexpr uint64_t kMs = 1'000'000ULL;
    constexpr uint64_t t0 = 1000ULL * 1000ULL * kMs;
    bench::CandumpReplaySource src(log, true);
    bench::CandumpReplaySource once(log, false);
    std::remove(log);

    check(src.duration_ns() == 47 * kMs, "duration");
    check(src.window_count(10 * kMs) == 5, "window count");
    check(src.max_window_frames(10 * kMs) == 2, "largest window");

    std::vector<bench::CanFrame> batch;
    batch.reserve(8);
    const std::size_t expected[] = {2, 1, 0, 0, 2};
    const uint64_t period = 47 * kMs + bench::kReplayLoopGapNs;
    uint64_t last_end = 0, last_frame = 0, end = 0;
    for (uint64_t pass = 0; pass < 3; ++pass) {
        for (std::size_t w = 0; w < 5; ++w) {
            check(src.next_window(batch, 10 * kMs, end), "window available");
            check(batch.size() == expected[w], "frames in window");
            check(end == t0 + (w + 1) * 10 * kMs + pass * period, "window end");
            check(end > last_end, "window end increases");
            for (const auto& f : batch) {
                check(f.timestamp_ns > last_frame, "frame time increases across loops");
                check(f.timestamp_ns >= last_end || last_end == 0, "frame not older than the previous tick");
                check(f.timestamp_ns < end, "frame before its window end");
                last_frame = f.timestamp_ns;
            }
            last_end = end;
        }
    }

    // Frame-count mode shifts too, also when one batch straddles the wrap.
    src.reset();
    check(src.next_batch(batch, 4) == 4 && batch[0].timestamp_ns == t0, "batch after reset");
    check(src.next_batch(batch, 3) == 3 && batch[0].timestamp_ns == t0 + 47 * kMs &&
          batch[1].timestamp_ns == t0 + period && batch[2].timestamp_ns == t0 + period + 5 * kMs, "shift across wrap");

    for (std::size_t w = 0; w < 5; ++w) check(once.next_window(batch, 10 * kMs, end), "non-looping window");
    check(!once.next_window(batch, 10 * kMs, end) && batch.empty(), "non-looping source ends");

    if (failures == 0) std::printf("window batching and loop shift ok\n");
    return failures == 0 ? 0 : 1;
}
