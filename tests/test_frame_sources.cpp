#include "bench/CandumpReplaySource.hpp"
#include "bench/IFrameSource.hpp"
#include "bench/SignalTable.hpp"
#include "bench/SyntheticSource.hpp"

#include <cmath>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <vector>

int main() {
    // 1. Integer timestamp precision test (Fix #9)
    const std::string tmp_log = "test_candump_tmp.log";
    {
        std::ofstream ofs(tmp_log);
        ofs << "(1766210000.123456) vcan0 12A#1122334455667788\n";
        ofs << "(1766210000.123457) vcan0 101#AABBCCDDEEFF0011\n";
        ofs << "(1766210001.5) vcan0 180##00102030405060708\n";
    }

    const auto loaded = bench::load_candump_log(tmp_log);
    if (loaded.size() != 3) {
        std::cerr << "Expected 3 frames from candump log, got " << loaded.size() << "\n";
        std::remove(tmp_log.c_str());
        return 1;
    }
    if (loaded[0].timestamp_ns != 1766210000123456000ULL ||
        loaded[1].timestamp_ns != 1766210000123457000ULL ||
        loaded[2].timestamp_ns != 1766210001500000000ULL) {
        std::cerr << "Integer timestamp mismatch: " << loaded[0].timestamp_ns << ", "
                  << loaded[1].timestamp_ns << ", " << loaded[2].timestamp_ns << "\n";
        std::remove(tmp_log.c_str());
        return 1;
    }
    if (loaded[0].can_id != 0x12A || loaded[0].dlc != 8 || loaded[0].data[0] != 0x11 ||
        loaded[2].can_id != 0x180 || loaded[2].data[0] != 0x01) {
        std::cerr << "Candump payload/ID parse mismatch\n";
        std::remove(tmp_log.c_str());
        return 1;
    }

    bench::CandumpReplaySource replay(tmp_log, true);
    std::vector<bench::CanFrame> batch;
    batch.reserve(10);
    if (replay.next_batch(batch, 2) != 2 || batch[0].can_id != 0x12A || batch[1].can_id != 0x101) {
        std::cerr << "CandumpReplaySource batch 1 mismatch\n";
        std::remove(tmp_log.c_str());
        return 1;
    }
    if (replay.next_batch(batch, 2) != 2 || batch[0].can_id != 0x180 || batch[1].can_id != 0x12A) {
        std::cerr << "CandumpReplaySource loop wrap mismatch\n";
        std::remove(tmp_log.c_str());
        return 1;
    }
    replay.reset();
    if (replay.next_batch(batch, 1) != 1 || batch[0].can_id != 0x12A) {
        std::cerr << "CandumpReplaySource reset mismatch\n";
        std::remove(tmp_log.c_str());
        return 1;
    }
    std::remove(tmp_log.c_str());

    // 2. Priming batch coverage (Amendment 5)
    const uint32_t N = 500;
    const auto tbl = bench::SignalTable::make_synthetic(N, bench::IdMappingMode::Sparse, 42);
    std::vector<bench::CanFrame> prime;
    bench::build_priming_batch(tbl, prime);
    if (prime.size() != N) {
        std::cerr << "Priming batch size mismatch\n";
        return 1;
    }
    std::vector<uint32_t> seen(N, 0);
    for (const auto& f : prime) {
        const auto d = bench::decode_can_frame(f, tbl);
        if (!d.valid || d.sensor_idx >= N) {
            std::cerr << "Invalid priming frame\n";
            return 1;
        }
        ++seen[d.sensor_idx];
    }
    for (uint32_t i = 0; i < N; ++i) {
        if (seen[i] != 1) {
            std::cerr << "Channel " << i << " primed " << seen[i] << " times (expected 1)\n";
            return 1;
        }
    }

    // 3. SyntheticSource rate-weighted periodic proportions (Amendment 1)
    bench::SyntheticSource periodic(tbl, false, 42);
    std::vector<uint64_t> counts_by_period(3, 0); // 0: 10ms, 1: 50ms, 2: 100ms
    batch.reserve(1000);
    for (int t = 0; t < 200; ++t) {
        periodic.next_batch(batch, 500);
        for (const auto& f : batch) {
            const auto* entry = tbl.lookup(f.can_id);
            if (!entry) {
                std::cerr << "Periodic frame not in SignalTable\n";
                return 1;
            }
            if (entry->period_ms == 10) ++counts_by_period[0];
            else if (entry->period_ms == 50) ++counts_by_period[1];
            else ++counts_by_period[2];
        }
    }
    // 20% * 10 = 2.0, 30% * 2 = 0.6, 50% * 1 = 0.5 -> total 3.1
    // Expected ratios: 10ms ~ 2.0/3.1 = 64.5%, 50ms ~ 0.6/3.1 = 19.4%, 100ms ~ 0.5/3.1 = 16.1%
    const double total = static_cast<double>(counts_by_period[0] + counts_by_period[1] + counts_by_period[2]);
    const double f10   = static_cast<double>(counts_by_period[0]) / total;
    const double f50   = static_cast<double>(counts_by_period[1]) / total;
    const double f100  = static_cast<double>(counts_by_period[2]) / total;
    if (std::fabs(f10 - (2.0 / 3.1)) > 0.03 ||
        std::fabs(f50 - (0.6 / 3.1)) > 0.03 ||
        std::fabs(f100 - (0.5 / 3.1)) > 0.03) {
        std::cerr << "Periodic rate weights off: f10=" << f10 << " f50=" << f50 << " f100=" << f100 << "\n";
        return 1;
    }

    if (std::fabs(bench::SyntheticSource::implied_channel_hz(500, 1000) - 50.0) > 1e-9) {
        std::cerr << "Implied channel Hz calculation mismatch\n";
        return 1;
    }

    std::cout << "Frame sources checks passed.\n";
    return 0;
}
