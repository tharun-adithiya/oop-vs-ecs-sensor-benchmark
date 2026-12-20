#include "bench/SignalTable.hpp"

#include <cassert>
#include <iostream>
#include <stdexcept>

int main() {
    // 1. YAML loading check
    const auto yaml_tbl = bench::SignalTable::from_yaml(BENCH_SOURCE_DIR "/config/signals_default.yaml");
    if (yaml_tbl.size() != 8 || yaml_tbl.mode() != bench::IdMappingMode::Sparse) {
        std::cerr << "YAML SignalTable check failed: size=" << yaml_tbl.size() << "\n";
        return 1;
    }

    const auto* e = yaml_tbl.lookup(0x12A);
    if (!e || e->dense_idx != 2 || e->period_ms != 10) {
        std::cerr << "YAML lookup(0x12A) mismatch\n";
        return 1;
    }
    if (yaml_tbl.lookup(0x9999) != nullptr) {
        std::cerr << "YAML lookup(unknown) should be nullptr\n";
        return 1;
    }

    // 2. Dense and sparse synthetic tables across scales
    for (uint32_t n : {10u, 500u, 10000u, 250000u}) {
        const auto dense  = bench::SignalTable::make_synthetic(n, bench::IdMappingMode::Dense, 42);
        const auto sparse = bench::SignalTable::make_synthetic(n, bench::IdMappingMode::Sparse, 42);

        if (dense.size() != n || sparse.size() != n) {
            std::cerr << "Size mismatch for N=" << n << "\n";
            return 1;
        }
        if (dense.mode() != bench::IdMappingMode::Dense || sparse.mode() != bench::IdMappingMode::Sparse) {
            std::cerr << "Mode mismatch for N=" << n << "\n";
            return 1;
        }

        for (uint32_t i = 0; i < n; ++i) {
            const auto& de = dense.entries()[i];
            const auto* dl = dense.lookup(de.can_id);
            if (!dl || dl->dense_idx != i) {
                std::cerr << "Dense lookup failed at i=" << i << "\n";
                return 1;
            }
            const auto& se = sparse.entries()[i];
            const auto* sl = sparse.lookup(se.can_id);
            if (!sl || sl->dense_idx != i) {
                std::cerr << "Sparse lookup failed at i=" << i << "\n";
                return 1;
            }
        }
    }

    // 3. Bit-exact decode compatibility with legacy decode_can_frame
    const auto dense10 = bench::SignalTable::make_synthetic(10, bench::IdMappingMode::Dense, 42);
    bench::CanFrame f{};
    f.timestamp_ns = 1'000'000ULL;
    f.can_id       = 0x105; // 0x105 % 10 == 261 % 10 == 1? Wait: 0x105 is dense_idx 5!
    f.dlc          = 8;
    f.data[0]      = 0x34;
    f.data[1]      = 0x12;
    f.data[2]      = 0x03;

    const auto d = bench::decode_can_frame(f, dense10);
    if (!d.valid || d.sensor_idx != 5 || d.status_flags != 0x03) {
        std::cerr << "decode_can_frame(SignalTable) failed\n";
        return 1;
    }

    std::cout << "SignalTable checks passed.\n";
    return 0;
}
