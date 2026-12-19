#include "SensorCommon.hpp"
#include "bench/Verification.hpp"

#include <iostream>
#include <vector>

int main() {
    const std::vector<uint32_t> sensor_counts = {10, 100, 1000, 10000};
    const uint32_t num_frames = 2000;

    for (uint32_t n : sensor_counts) {
        const auto trace = bench::generate_synthetic_can_trace(n, num_frames, 42);

        auto p_encap = bench::make_oop_encapsulated_pipeline();
        auto p_poly  = bench::make_oop_polymorphic_pipeline();
        auto p_split = bench::make_oop_hot_cold_pipeline();
        auto p_ecs   = bench::make_ecs_entt_pipeline();

        if (!bench::verify_equivalence(*p_encap, *p_poly, n, trace) ||
            !bench::verify_equivalence(*p_encap, *p_split, n, trace) ||
            !bench::verify_equivalence(*p_encap, *p_ecs, n, trace)) {
            std::cerr << "Equivalence check failed at N=" << n << "\n";
            return 1;
        }
    }

    std::cout << "All equivalence checks passed.\n";
    return 0;
}
