// Round trip: physical value -> encode_raw -> candump text -> loader -> SignalTable decode.
#include "bench/Sha256.hpp"
#include "bench/SignalCodec.hpp"
#include "bench/SignalTable.hpp"

#include <yaml-cpp/yaml.h>

#include <cmath>
#include <cstdio>
#include <fstream>
#include <vector>

int main() {
    const std::string yaml = BENCH_SOURCE_DIR "/config/signals_ego.yaml";
    const std::string log = "test_trace_codec_tmp.candump";
    const auto table = bench::SignalTable::from_yaml(yaml);
    const YAML::Node signals = YAML::LoadFile(yaml)["signals"];
    constexpr int kSteps = 997;

    std::vector<double> sent;
    {
        std::ofstream out(log);
        for (const auto& s : signals) {
            const double lo = s["valid_range"][0].as<double>();
            const double hi = s["valid_range"][1].as<double>();
            for (int i = 0; i <= kSteps; ++i) {
                const double value = lo + (hi - lo) * i / kSteps;
                bool clamped = false;
                const uint16_t raw = bench::encode_raw(value, s["scale"].as<double>(), s["offset"].as<double>(), &clamped);
                if (clamped) {
                    std::printf("[FAIL] %s: valid value %f cannot be encoded\n", s["name"].as<std::string>().c_str(), value);
                    return 1;
                }
                char line[64];
                bench::format_candump_line(line, sizeof(line), 1'000'000'000 + static_cast<int64_t>(sent.size()),
                                           s["can_id"].as<uint32_t>(), raw);
                out << line;
                sent.push_back(value);
            }
        }
    }

    const auto frames = bench::load_candump_log(log);
    std::remove(log.c_str());
    if (frames.size() != sent.size()) {
        std::printf("[FAIL] wrote %zu frames, loaded %zu\n", sent.size(), frames.size());
        return 1;
    }
    for (std::size_t i = 0; i < frames.size(); ++i) {
        const auto d = bench::decode_can_frame(frames[i], table);
        const auto* e = table.lookup(frames[i].can_id);
        // Half a quantisation step, plus float rounding in the decoder.
        const double limit = e ? 0.5 * e->scale + 2e-4 : 0.0;
        if (!d.valid || d.status_flags != 0 || std::fabs(d.raw_value - sent[i]) > limit ||
            frames[i].timestamp_ns != (1'000'000'000ULL + i) * 1000ULL) {
            std::printf("[FAIL] frame %zu (id 0x%X): sent %f, decoded %f\n", i, frames[i].can_id, sent[i], d.raw_value);
            return 1;
        }
    }

    // Out-of-range values clamp and never produce the reserved fault value.
    bool low = false, high = false;
    if (bench::encode_raw(-1e9, 0.01, 0.0, &low) != 0 || bench::encode_raw(1e9, 0.01, 0.0, &high) != 0xFFFE || !low || !high) {
        std::printf("[FAIL] clamping\n");
        return 1;
    }
    // FIPS 180-4 known answers for the hash written to the replay metadata.
    if (bench::sha256_hex("") != "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855" ||
        bench::sha256_hex("abc") != "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad" ||
        bench::sha256_hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq") !=
            "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1") {
        std::printf("[FAIL] sha256\n");
        return 1;
    }
    std::printf("round trip ok: %zu signals, %zu values\n", signals.size(), sent.size());
    return 0;
}
