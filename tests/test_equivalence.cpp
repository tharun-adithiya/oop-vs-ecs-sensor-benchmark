#include "SensorCommon.hpp"
#include "bench/IFrameSource.hpp"
#include "bench/SignalTable.hpp"
#include "bench/SyntheticSource.hpp"
#include "bench/Verification.hpp"

#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

int main(int argc, char** argv) {
    const std::vector<std::string> candidate_names = {
        "OOP_Polymorphic",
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

    std::vector<uint32_t> sensor_counts = {10, 100, 1000, 10000};
    uint32_t num_frames = 2000;

    if (argc == 3 && std::string(argv[1]) == "--scale") {
        const uint32_t n = static_cast<uint32_t>(std::stoul(argv[2]));
        sensor_counts = {n};
        num_frames = 20'000;
    }

    // 1. Legacy modulo equivalence across all variants
    for (uint32_t n : sensor_counts) {
        const auto trace = bench::generate_synthetic_can_trace(n, num_frames, 42);
        auto p_encap = bench::make_oop_encapsulated_pipeline();
        for (const auto& cname : candidate_names) {
            auto cand = bench::make_pipeline_by_name(cname);
            if (!bench::verify_equivalence(*p_encap, *cand, n, trace)) {
                std::cerr << "Legacy equivalence check failed for " << cname << " at N=" << n << "\n";
                return 1;
            }
        }
    }

    // 2. Dense & Sparse SignalTable + priming + separated churn equivalence across all variants
    for (bench::IdMappingMode mode : {bench::IdMappingMode::Dense, bench::IdMappingMode::Sparse}) {
        for (uint32_t n : sensor_counts) {
            const auto tbl = bench::SignalTable::make_synthetic(n, mode, 42);
            std::vector<bench::CanFrame> prime;
            bench::build_priming_batch(tbl, prime);

            bench::SyntheticSource src(tbl, false, 42);
            std::vector<bench::CanFrame> batch;
            batch.reserve(num_frames);
            src.next_batch(batch, num_frames);

            auto p_encap = bench::make_oop_encapsulated_pipeline();
            for (const auto& cname : candidate_names) {
                auto cand = bench::make_pipeline_by_name(cname);
                if (!bench::verify_equivalence_table(*p_encap, *cand, tbl, prime, batch)) {
                    std::cerr << "Table equivalence check failed for " << cname
                              << " (" << bench::to_string(mode) << ") at N=" << n << "\n";
                    return 1;
                }
            }
        }
    }

    std::cout << "All equivalence checks passed across 8 variants x Dense/Sparse x churn modes.\n";
    return 0;
}
