#include "SensorCommon.hpp"

#include <cstdio>
#include <fstream>
#include <random>
#include <stdexcept>

namespace bench {

std::vector<CanFrame> load_candump_log(const std::string& filepath) {
    std::ifstream infile(filepath);
    if (!infile.is_open()) {
        throw std::runtime_error("Failed to open CAN log file: " + filepath);
    }

    std::vector<CanFrame> frames;
    std::string line;
    while (std::getline(infile, line)) {
        if (line.empty() || line[0] != '(') continue;

        double ts_sec = 0.0;
        char iface[32] = {0};
        uint32_t can_id = 0;
        char payload_hex[32] = {0};

        // Format: (1733741000.123456) vcan0 12A#1122334455667788
        if (std::sscanf(line.c_str(), "(%lf) %31s %x#%31s", &ts_sec, iface, &can_id, payload_hex) == 4) {
            CanFrame f{};
            f.timestamp_ns = static_cast<uint64_t>(ts_sec * 1e9);
            f.can_id       = can_id;

            std::size_t hex_len = std::strlen(payload_hex);
            f.dlc = static_cast<uint8_t>(hex_len / 2);
            if (f.dlc > 8) f.dlc = 8;

            for (uint8_t i = 0; i < f.dlc; ++i) {
                unsigned int byte_val = 0;
                std::sscanf(&payload_hex[i * 2], "%2x", &byte_val);
                f.data[i] = static_cast<uint8_t>(byte_val);
            }
            frames.push_back(f);
        }
    }
    return frames;
}

std::vector<CanFrame> generate_synthetic_can_trace(uint32_t num_sensors, uint32_t num_frames, uint64_t seed) {
    std::vector<CanFrame> frames;
    frames.reserve(num_frames);

    std::mt19937_64 rng(seed);
    std::uniform_int_distribution<uint32_t> sensor_dist(0, num_sensors > 0 ? num_sensors - 1 : 0);
    std::uniform_int_distribution<uint16_t> val_dist(1000, 60000);
    std::uniform_int_distribution<uint8_t>  flag_dist(0, 3);

    uint64_t current_ns = 1'000'000'000ULL;
    for (uint32_t i = 0; i < num_frames; ++i) {
        CanFrame f{};
        f.timestamp_ns = current_ns;
        // Standard 11-bit/29-bit CAN ID mapping cleanly to sensor index
        f.can_id = 0x100 + sensor_dist(rng);
        f.dlc    = 8;

        uint16_t raw_u16 = val_dist(rng);
        std::memcpy(&f.data[0], &raw_u16, sizeof(uint16_t));
        f.data[2] = flag_dist(rng);

        frames.push_back(f);
        current_ns += 50'000ULL; // 20 kHz synthetic bus cadence
    }

    return frames;
}

} // namespace bench
