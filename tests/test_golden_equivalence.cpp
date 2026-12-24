#include "SensorCommon.hpp"
#include "bench/SignalTable.hpp"

#include <cmath>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace {

bench::CanFrame make_frame(uint32_t can_id, uint64_t ts_ns, uint16_t raw_u16, uint8_t flags) {
    bench::CanFrame f{};
    f.timestamp_ns = ts_ns;
    f.can_id       = can_id;
    f.dlc          = 8;
    std::memcpy(&f.data[0], &raw_u16, sizeof(uint16_t));
    f.data[2] = flags;
    return f;
}

bool approx(float a, float b, float eps = 1e-5f) {
    return std::fabs(a - b) <= eps;
}

} // namespace

int main() {
    // Tiny 4-channel sparse SignalTable (independent of compute_* kernels):
    // scale = 0.0125, offset = -100.0
    const std::string tmp_yaml = "test_golden_signals.yaml";
    {
        FILE* fp = std::fopen(tmp_yaml.c_str(), "w");
        if (!fp) return 1;
        std::fprintf(fp,
            "signals:\n"
            "  - can_id: 0x101\n    dense_idx: 0\n    period_ms: 10\n"
            "  - can_id: 0x205\n    dense_idx: 1\n    period_ms: 50\n"
            "  - can_id: 0x310\n    dense_idx: 2\n    period_ms: 100\n"
            "  - can_id: 0x412\n    dense_idx: 3\n    period_ms: 100\n");
        std::fclose(fp);
    }
    const auto table = bench::SignalTable::from_yaml(tmp_yaml);
    std::remove(tmp_yaml.c_str());

    // Trace (hand-worked):
    // idx 0 (0x101): raw_u16=16000 -> 100.0f @ 1.0ms (flags 0x01), then raw_u16=24000 -> 200.0f @ 2.0ms (flags 0x02)
    //   filtered = 0.15*200 + 0.85*100 = 115.0f, peak = 200.0f, update_count = 2, flags = 0x02
    // idx 1 (0x205): raw_u16=10000 -> 25.0f @ 1.5ms (flags 0x00)
    //   filtered = 25.0f, peak = 25.0f, update_count = 1, flags = 0x00
    // idx 2 (0x310): raw_u16=52000 -> 550.0f @ 2.5ms (flags 0x00)
    //   filtered = 550.0f, peak = 550.0f, update_count = 1, flags = 0x00
    // idx 3 (0x412): no frames -> filtered = 0.0f, update_count = 0, flags = 0x00
    const std::vector<bench::CanFrame> trace = {
        make_frame(0x101, 1'000'000ULL, 16000u, 0x01u),
        make_frame(0x205, 1'500'000ULL, 10000u, 0x00u),
        make_frame(0x101, 2'000'000ULL, 24000u, 0x02u),
        make_frame(0x310, 2'500'000ULL, 52000u, 0x00u),
        make_frame(0x7FF, 2'600'000ULL, 12345u, 0x00u) // unknown CAN ID: must be ignored
    };

    const std::vector<std::string> variants = {
        "OOP_Polymorphic",
        "OOP_Encapsulated",
        "Manual_SoA_HotCold",
        "Manual_SoA_IndexList",
        "Manual_SoA_Bitset",
        "ECS_EnTT",
        "ECS_EnTT_FlagOnly",
        "ECS_EnTT_OwningGroup",
        "ECS_EnTT_ViewGet",
        "ECS_EnTT_RegistryGet",
        "ECS_EnTT_PoolEach",
        "ECS_EnTT_ViewEach",
        "ECS_EnTT_RawPages"
    };

    for (const auto& name : variants) {
        auto pipe = bench::make_pipeline_by_name(name);
        pipe->init_with_table(table);
        pipe->process_batch(trace);

        // Verify post-ingest hand-worked values
        if (pipe->get_update_count(0) != 2 || !approx(pipe->get_filtered_value(0), 115.0f) ||
            pipe->get_status_flags(0) != 0x02u ||
            pipe->get_update_count(1) != 1 || !approx(pipe->get_filtered_value(1), 25.0f) ||
            pipe->get_update_count(2) != 1 || !approx(pipe->get_filtered_value(2), 550.0f) ||
            pipe->get_update_count(3) != 0 || !approx(pipe->get_filtered_value(3), 0.0f)) {
            std::cerr << "[FAIL] Golden post-ingest mismatch in " << name << "\n";
            return 1;
        }

        // Fusion tick at now=3.0ms, timeout=1.0ms:
        // idx 0: age 1.0ms (not > 1.0ms) -> fused = 0.75*115 + 0.25*200 = 136.25f, flags = 0x02
        // idx 1: age 1.5ms (> 1.0ms)     -> fused = 25.0f, flags = 0x80
        // idx 2: age 0.5ms               -> fused = 550.0f, flags = 0x00
        // idx 3: update_count == 0       -> fused = 0.0f, flags = 0x00
        pipe->run_fusion_tick(3'000'000ULL, 1'000'000ULL);
        if (!approx(pipe->get_fused_value(0), 136.25f) || pipe->get_status_flags(0) != 0x02u ||
            !approx(pipe->get_fused_value(1), 25.0f)   || pipe->get_status_flags(1) != 0x80u ||
            !approx(pipe->get_fused_value(2), 550.0f)  || pipe->get_status_flags(2) != 0x00u ||
            !approx(pipe->get_fused_value(3), 0.0f)    || pipe->get_status_flags(3) != 0x00u) {
            std::cerr << "[FAIL] Golden post-fusion mismatch in " << name << "\n";
            return 1;
        }

        // Branch-heavy tick at now=3.0ms:
        // idx 0: filtered 115 in [50,450] -> flags &= ~0x06 -> 0x00, spread 85 in [25,180] -> fused = (115+200)*0.5 = 157.5f
        // idx 1: filtered 25 < 50 -> flags |= 0x04 -> 0x84, spread=0 < 25 -> fused = 25.0f
        // idx 2: filtered 550 > 450 -> flags |= 0x02 -> 0x02, spread=0 < 25 -> fused = 550.0f
        // idx 3: update_count==0 -> flags |= 0x01 -> 0x01, fused = 0.0f
        pipe->run_branch_heavy_tick(3'000'000ULL);
        if (!approx(pipe->get_fused_value(0), 157.5f) || pipe->get_status_flags(0) != 0x00u ||
            !approx(pipe->get_fused_value(1), 25.0f)  || pipe->get_status_flags(1) != 0x84u ||
            !approx(pipe->get_fused_value(2), 550.0f) || pipe->get_status_flags(2) != 0x02u ||
            !approx(pipe->get_fused_value(3), 0.0f)   || pipe->get_status_flags(3) != 0x01u) {
            std::cerr << "[FAIL] Golden post-branch mismatch in " << name << "\n";
            return 1;
        }

        // Churn density=50% (2 active of 4), verify active count & checksum consistency across all variants
        pipe->init_churn_state(50, 42ULL);
        const uint64_t chk0 = pipe->churn_consume_phase();
        pipe->churn_toggle_phase(50);
        const uint64_t chk1 = pipe->churn_consume_phase();
        if (chk0 == 0 && chk1 == 0) {
            std::cerr << "[FAIL] Unexpected zero churn checksum in " << name << "\n";
            return 1;
        }
    }

    // Cross-verify exact churn checksums match OOP_Encapsulated on golden trace
    auto base = bench::make_oop_encapsulated_pipeline();
    base->init_with_table(table);
    base->process_batch(trace);
    base->init_churn_state(50, 42ULL);
    const uint64_t expected_chk0 = base->churn_consume_phase();
    base->churn_toggle_phase(50);
    const uint64_t expected_chk1 = base->churn_consume_phase();

    for (const auto& name : variants) {
        auto cand = bench::make_pipeline_by_name(name);
        cand->init_with_table(table);
        cand->process_batch(trace);
        cand->init_churn_state(50, 42ULL);
        const uint64_t c0 = cand->churn_consume_phase();
        cand->churn_toggle_phase(50);
        const uint64_t c1 = cand->churn_consume_phase();
        if (c0 != expected_chk0 || c1 != expected_chk1) {
            std::cerr << "[FAIL] Golden churn checksum mismatch for " << name << "\n";
            return 1;
        }
    }

    std::cout << "Golden-value equivalence checks passed across all 8 variants.\n";
    return 0;
}
