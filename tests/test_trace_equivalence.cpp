// Replays tests/data/mini_trace.candump through every pipeline and requires identical state.
// The fixture is the lines of traces/ego_run1.candump with 1030.5 s <= time < 1032.0 s:
// yaw_rate is absent until its dropout ends at 1031.0 s, and wheel_speed_fl has the
// injected 0xFFFF frame at 1031.2 s.
#include "bench/TraceReplay.hpp"
#include "bench/Verification.hpp"

#include <cstdio>
#include <memory>
#include <vector>

int main() {
    const std::string fixture = BENCH_SOURCE_DIR "/tests/data/mini_trace.candump";
    const auto table = bench::SignalTable::from_yaml(BENCH_SOURCE_DIR "/config/signals_ego.yaml");
    const uint32_t n = table.size();
    const std::vector<std::string> names = {
        "OOP_Polymorphic",     "OOP_Encapsulated",      "Manual_SoA_HotCold",   "Manual_SoA_IndexList",
        "Manual_SoA_Bitset",   "ECS_EnTT",              "ECS_EnTT_FlagOnly",    "ECS_EnTT_OwningGroup",
        "ECS_EnTT_ViewGet",    "ECS_EnTT_PoolGet",      "ECS_EnTT_RegistryGet", "ECS_EnTT_PoolEach",
        "ECS_EnTT_ViewEach",   "ECS_EnTT_RawPages"};

    // The fixture must still contain what it is there to exercise.
    const auto frames = bench::load_candump_log(fixture);
    uint32_t faults = 0, yaw = 0;
    for (const auto& f : frames) {
        if (f.can_id == 0x100 && f.data[0] == 0xFF && f.data[1] == 0xFF) ++faults;
        if (f.can_id == 0x115) ++yaw;
    }
    if (faults != 1 || yaw != 100) {
        std::printf("[FAIL] fixture has %u fault frames and %u yaw_rate frames, expected 1 and 100\n", faults, yaw);
        return 1;
    }

    // Time windows and fixed frames per tick, two passes each, compared after every tick.
    for (uint32_t frames_per_tick : {0u, 15u}) {
        bench::TraceReplay replay(fixture, table, frames_per_tick);
        bench::ReplayPass pass = replay.make_pass();
        std::vector<std::unique_ptr<bench::ISensorPipeline>> pipes;
        for (const auto& name : names) {
            pipes.push_back(bench::make_pipeline_by_name(name));
            pipes.back()->init_with_table(table);
            pipes.back()->process_batch(replay.priming());
        }
        for (int p = 0; p < 2; ++p) {
            replay.fill_next_pass(pass);
            for (std::size_t t = 0; t < pass.ticks.size(); ++t) {
                uint64_t expected = 0;
                for (std::size_t i = 0; i < pipes.size(); ++i) {
                    bench::run_replay_tick(*pipes[i], pass.ticks[t], pass.now_ns[t]);
                    const uint64_t hash = bench::pipeline_state_hash(*pipes[i], n);
                    if (i == 0) {
                        expected = hash;
                    } else if (hash != expected) {
                        std::printf("[FAIL] %s differs from %s: frames_per_tick %u, pass %d, tick %zu\n",
                                    names[i].c_str(), names[0].c_str(), frames_per_tick, p, t);
                        return 1;
                    }
                }
            }
        }
    }

    bench::TraceReplay replay(fixture, table);
    for (std::size_t i = 1; i < names.size(); ++i) {
        auto baseline = bench::make_pipeline_by_name(names[0]);
        auto candidate = bench::make_pipeline_by_name(names[i]);
        if (!bench::verify_equivalence_table(*baseline, *candidate, table, replay.priming(), frames)) return 1;
    }
    std::printf("trace equivalence ok: %zu pipelines, %zu frames\n", names.size(), frames.size());
    return 0;
}
