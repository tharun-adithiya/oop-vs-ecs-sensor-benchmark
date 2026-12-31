// Replicated replay of traces/ego_clean.candump.
//   test_replicated_trace               structure: R = 1 equals plain replay, IDs, time, orders
//   test_replicated_trace equivalence   all pipelines agree on every window at R = 10
//   test_replicated_trace large         two pipelines agree over 50 windows at R = 1000
#include "bench/ReplicatedTrace.hpp"
#include "bench/Verification.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <tuple>
#include <unordered_set>
#include <vector>

namespace {

const std::string kTrace = BENCH_SOURCE_DIR "/traces/ego_clean.candump";
int failures = 0;

void check(bool ok, const char* what) {
    if (!ok && ++failures <= 10) std::printf("[FAIL] %s\n", what);
}

auto key(const bench::CanFrame& f) {
    uint64_t data = 0;
    std::memcpy(&data, f.data, sizeof(data));
    return std::make_tuple(f.timestamp_ns, f.can_id, f.dlc, data);
}

bool same_frames(const std::vector<bench::CanFrame>& a, const std::vector<bench::CanFrame>& b) {
    return a.size() == b.size() &&
           std::equal(a.begin(), a.end(), b.begin(), [](const auto& x, const auto& y) { return key(x) == key(y); });
}

void structure(const bench::SignalTable& base) {
    // R = 1 must be the plain replay, frame for frame, over two passes.
    bench::TraceReplay plain(kTrace, base);
    bench::ReplayPass pass = plain.make_pass();
    bench::ReplicatedTrace one(kTrace, base, 1, bench::WindowOrder::SortedById);
    check(one.windows_per_pass() == plain.ticks_per_pass(), "R=1 window count");
    check(same_frames(one.priming(), plain.priming()), "R=1 priming");
    std::vector<bench::CanFrame> window;
    window.reserve(one.max_window_frames());
    for (uint64_t p = 0; p < 2; ++p) {
        plain.fill_next_pass(pass);
        for (std::size_t w = 0; w < pass.ticks.size(); ++w) {
            const uint64_t index = p * pass.ticks.size() + w;
            one.fill_window(index, window);
            check(same_frames(window, pass.ticks[w]), "R=1 window differs from plain replay");
            check(one.window_end_ns(index) == pass.now_ns[w], "R=1 window end");
        }
    }

    // R = 10: unique IDs, monotonic time, and the two orders hold the same frames.
    constexpr uint32_t R = 10;
    bench::ReplicatedTrace sorted(kTrace, base, R, bench::WindowOrder::SortedById);
    bench::ReplicatedTrace shuffled(kTrace, base, R, bench::WindowOrder::Shuffled);
    const uint32_t n = sorted.table().size();
    check(n == R * base.size(), "R=10 channel count");
    std::unordered_set<uint32_t> ids;
    for (const auto& f : sorted.priming()) {
        const auto* e = sorted.table().lookup(f.can_id);
        check(e && ids.insert(f.can_id).second, "R=10 priming IDs unique and known");
        check(e && e->dense_idx == ids.size() - 1, "R=10 dense index = k * signals + i");
    }
    check(ids.size() == n, "R=10 every channel primed");
    check(sorted.shift(0) == 0 && sorted.copies_sharing_shift() == 0, "R=10 shifts");
    std::unordered_set<uint32_t> shifts;
    for (uint32_t k = 0; k < R; ++k) shifts.insert(sorted.shift(k));
    check(shifts.size() == R, "R=10 shifts distinct");

    std::vector<bench::CanFrame> a, b, resorted;
    a.reserve(sorted.max_window_frames());
    b.reserve(shuffled.max_window_frames());
    uint64_t last_end = 0;
    double ascending_sorted = 0, ascending_shuffled = 0;
    const std::size_t windows = sorted.windows_per_pass();
    for (uint64_t w = 0; w < windows + 100; ++w) {  // runs past the first pass
        const auto* data_before = a.data();
        sorted.fill_window(w, a);
        shuffled.fill_window(w, b);
        check(a.data() == data_before || w == 0, "fill_window reallocated");
        const uint64_t end = sorted.window_end_ns(w);
        check(end > last_end, "window end increases");
        std::unordered_set<uint32_t> in_window;
        for (const auto& f : a) {
            check(in_window.insert(f.can_id).second, "duplicate CAN ID in a window");
            check(f.timestamp_ns >= end - bench::kTraceWindowNs && f.timestamp_ns < end, "frame outside its window");
        }
        resorted = b;
        std::sort(resorted.begin(), resorted.end(), [](const auto& x, const auto& y) { return key(x) < key(y); });
        check(same_frames(a, resorted), "shuffled window holds different frames");
        ascending_sorted += bench::measure_access_pattern(a, sorted.table()).ascending_share;
        ascending_shuffled += bench::measure_access_pattern(b, shuffled.table()).ascending_share;
        last_end = end;
    }
    check(ascending_sorted / (windows + 100) > 0.99, "sorted_by_id should ascend");
    check(ascending_shuffled / (windows + 100) < 0.6, "shuffled should not ascend");

    // Same arguments give the same window.
    bench::ReplicatedTrace again(kTrace, base, R, bench::WindowOrder::Shuffled);
    again.fill_window(12345, a);
    shuffled.fill_window(12345, b);
    check(same_frames(a, b), "not deterministic");

    // More copies than windows: shifts repeat and are counted.
    bench::ReplicatedTrace many(kTrace, base, 6001, bench::WindowOrder::SortedById);
    check(many.copies_sharing_shift() == 2 && many.shift(6000) == many.shift(0), "shared shift count");
}

void equivalence(const bench::SignalTable& base) {
    const std::vector<std::string> names = {
        "OOP_Polymorphic",     "OOP_Encapsulated",      "Manual_SoA_HotCold",   "Manual_SoA_IndexList",
        "Manual_SoA_Bitset",   "ECS_EnTT",              "ECS_EnTT_FlagOnly",    "ECS_EnTT_OwningGroup",
        "ECS_EnTT_ViewGet",    "ECS_EnTT_PoolGet",      "ECS_EnTT_RegistryGet", "ECS_EnTT_PoolEach",
        "ECS_EnTT_ViewEach",   "ECS_EnTT_RawPages"};
    bench::ReplicatedTrace trace(kTrace, base, 10, bench::WindowOrder::Shuffled);
    std::vector<std::unique_ptr<bench::ISensorPipeline>> pipes, fresh;
    for (const auto& name : names) {
        pipes.push_back(bench::make_pipeline_by_name(name));
        pipes.back()->init_with_table(trace.table());
        pipes.back()->process_batch(trace.priming());
        fresh.push_back(bench::make_pipeline_by_name(name));
    }
    std::vector<bench::CanFrame> window;
    window.reserve(trace.max_window_frames());
    for (uint64_t w = 0; w < trace.windows_per_pass(); ++w) {
        trace.fill_window(w, window);
        uint64_t expected = 0;
        for (std::size_t i = 0; i < pipes.size(); ++i) {
            // State carried across windows, as in a benchmark run.
            bench::run_replay_tick(*pipes[i], window, trace.window_end_ns(w));
            const uint64_t hash = bench::pipeline_state_hash(*pipes[i], trace.table().size());
            if (i == 0) {
                expected = hash;
                continue;
            }
            check(hash == expected, names[i].c_str());
            // Each window on its own, from the priming state.
            check(bench::verify_equivalence_table(*fresh[0], *fresh[i], trace.table(), trace.priming(), window),
                  names[i].c_str());
        }
        if (failures) {
            std::printf("[FAIL] first at window %llu\n", static_cast<unsigned long long>(w));
            return;
        }
    }
    std::printf("equivalent: %zu pipelines, %zu windows, %u channels\n", names.size(), trace.windows_per_pass(),
                trace.table().size());
}

void large(const bench::SignalTable& base) {
    bench::ReplicatedTrace trace(kTrace, base, 1000, bench::WindowOrder::Shuffled);
    const uint32_t n = trace.table().size();
    auto a = bench::make_pipeline_by_name("Manual_SoA_HotCold");
    auto b = bench::make_pipeline_by_name("ECS_EnTT");
    bench::LookupCheck lookups;
    bench::check_lookups(trace.priming(), trace.table(), n, lookups);
    for (auto* pipe : {a.get(), b.get()}) {
        pipe->init_with_table(trace.table());
        pipe->process_batch(trace.priming());
    }
    std::vector<bench::CanFrame> window;
    window.reserve(trace.max_window_frames());
    for (uint64_t w = 0; w < 50; ++w) {
        trace.fill_window(w, window);
        bench::check_lookups(window, trace.table(), n, lookups);
        bench::run_replay_tick(*a, window, trace.window_end_ns(w));
        bench::run_replay_tick(*b, window, trace.window_end_ns(w));
        check(bench::pipeline_state_hash(*a, n) == bench::pipeline_state_hash(*b, n), "R=1000 state differs");
    }
    check(n == 36000 && lookups.misses == 0 && lookups.out_of_range == 0, "R=1000 lookups");

    // The check itself must see a miss and an index outside the channel range.
    std::vector<bench::CanFrame> bad(1, window.front());
    bad[0].can_id = 0x7FF;
    bench::LookupCheck seen;
    bench::check_lookups(bad, trace.table(), n, seen);
    bench::check_lookups(window, trace.table(), n / 2, seen);
    check(seen.misses == 1 && seen.out_of_range > 0, "lookup check does not detect faults");
}

}  // namespace

int main(int argc, char** argv) {
    const auto base = bench::SignalTable::from_yaml(BENCH_SOURCE_DIR "/config/signals_ego.yaml");
    if (argc > 1 && std::strcmp(argv[1], "equivalence") == 0) equivalence(base);
    else if (argc > 1 && std::strcmp(argv[1], "large") == 0) large(base);
    else structure(base);
    if (failures == 0) std::printf("ok\n");
    return failures == 0 ? 0 : 1;
}
