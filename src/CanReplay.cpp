#include "SensorCommon.hpp"
#include "bench/CandumpReplaySource.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <random>
#include <stdexcept>

namespace bench {

namespace {

bool parse_timestamp_ns(const char* ptr, const char* end, uint64_t& out_ns) noexcept {
    if (ptr >= end) return false;

    uint64_t sec = 0;
    bool has_sec = false;
    while (ptr < end && std::isdigit(static_cast<unsigned char>(*ptr))) {
        has_sec = true;
        sec = sec * 10ULL + static_cast<uint64_t>(*ptr - '0');
        ++ptr;
    }
    if (!has_sec) return false;

    uint64_t frac_ns = 0;
    if (ptr < end && *ptr == '.') {
        ++ptr;
        uint32_t digits = 0;
        while (ptr < end && std::isdigit(static_cast<unsigned char>(*ptr))) {
            if (digits < 9) {
                frac_ns = frac_ns * 10ULL + static_cast<uint64_t>(*ptr - '0');
                ++digits;
            }
            ++ptr;
        }
        while (digits < 9) {
            frac_ns *= 10ULL;
            ++digits;
        }
    }

    if (ptr != end) return false;
    out_ns = sec * 1'000'000'000ULL + frac_ns;
    return true;
}

inline int hex_nibble(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

} // namespace

std::vector<CanFrame> load_candump_log(const std::string& filepath) {
    std::ifstream infile(filepath);
    if (!infile.is_open()) {
        throw std::runtime_error("Failed to open CAN log file: " + filepath);
    }

    std::vector<CanFrame> frames;
    std::string line;
    while (std::getline(infile, line)) {
        if (line.empty() || line[0] != '(') continue;

        const auto close_paren = line.find(')');
        if (close_paren == std::string::npos || close_paren <= 1) continue;

        uint64_t ts_ns = 0;
        if (!parse_timestamp_ns(line.data() + 1, line.data() + close_paren, ts_ns)) {
            continue;
        }

        char iface[32] = {0};
        uint32_t can_id = 0;
        char payload_hex[132] = {0};

        // Format: (1733741000.123456) vcan0 12A#1122334455667788
        // Also tolerates CAN FD double-hash (ID##FHEX) by skipping flag nibble.
        const char* rest = line.c_str() + close_paren + 1;
        char extra_hash = '\0';
        int parsed = std::sscanf(rest, " %31s %x#%c%131s", iface, &can_id, &extra_hash, payload_hex);
        if (parsed < 3) continue;

        std::string hex_str;
        if (parsed == 4 && extra_hash == '#') {
            // CAN FD: first char after ## is flags; remaining chars are payload
            hex_str = (payload_hex[0] != '\0') ? (payload_hex + 1) : "";
        } else {
            // Classic CAN: extra_hash was actually the first hex digit of payload
            hex_str.push_back(extra_hash);
            if (parsed == 4) {
                hex_str += payload_hex;
            }
        }

        CanFrame f{};
        f.timestamp_ns = ts_ns;
        f.can_id       = can_id;

        const std::size_t byte_count = std::min<std::size_t>(hex_str.size() / 2, 8);
        f.dlc = static_cast<uint8_t>(byte_count);

        for (std::size_t i = 0; i < byte_count; ++i) {
            const int hi = hex_nibble(hex_str[i * 2]);
            const int lo = hex_nibble(hex_str[i * 2 + 1]);
            if (hi < 0 || lo < 0) break;
            f.data[i] = static_cast<uint8_t>((hi << 4) | lo);
        }
        frames.push_back(f);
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
        f.can_id = 0x100 + sensor_dist(rng);
        f.dlc    = 8;

        uint16_t raw_u16 = val_dist(rng);
        std::memcpy(&f.data[0], &raw_u16, sizeof(uint16_t));
        f.data[2] = flag_dist(rng);

        frames.push_back(f);
        current_ns += 50'000ULL;
    }

    return frames;
}

CandumpReplaySource::CandumpReplaySource(const std::string& filepath, bool loop)
    : frames_(load_candump_log(filepath)), loop_(loop) {}

std::size_t CandumpReplaySource::next_batch(std::vector<CanFrame>& out, uint32_t max_frames) {
    out.clear();
    if (frames_.empty() || max_frames == 0) {
        return 0;
    }
    for (uint32_t i = 0; i < max_frames; ++i) {
        if (cursor_ >= frames_.size()) {
            if (!loop_) break;
            cursor_ = 0;
            ++loop_index_;
        }
        CanFrame f = frames_[cursor_++];
        f.timestamp_ns += loop_index_ * (duration_ns() + kReplayLoopGapNs);
        out.push_back(f);
    }
    return out.size();
}

uint64_t CandumpReplaySource::duration_ns() const noexcept {
    return frames_.empty() ? 0ULL : frames_.back().timestamp_ns - frames_.front().timestamp_ns;
}

std::size_t CandumpReplaySource::window_count(uint64_t window_ns) const noexcept {
    if (frames_.empty() || window_ns == 0) return 0;
    return static_cast<std::size_t>(duration_ns() / window_ns) + 1;
}

std::size_t CandumpReplaySource::max_window_frames(uint64_t window_ns) const noexcept {
    std::size_t best = 0, run = 0;
    uint64_t current = 0;
    for (const auto& f : frames_) {
        const uint64_t w = window_ns ? (f.timestamp_ns - frames_.front().timestamp_ns) / window_ns : 0;
        run = (w == current) ? run + 1 : 1;
        current = w;
        best = std::max(best, run);
    }
    return best;
}

bool CandumpReplaySource::next_window(std::vector<CanFrame>& out, uint64_t window_ns, uint64_t& window_end_ns) {
    out.clear();
    const std::size_t windows = window_count(window_ns);
    if (windows == 0) return false;
    if (window_index_ >= windows) {
        if (!loop_) return false;
        window_index_ = 0;
        cursor_ = 0;
        ++loop_index_;
    }
    const uint64_t shift = loop_index_ * (duration_ns() + kReplayLoopGapNs);
    const uint64_t end = frames_.front().timestamp_ns + (window_index_ + 1) * window_ns;
    while (cursor_ < frames_.size() && frames_[cursor_].timestamp_ns < end) {
        CanFrame f = frames_[cursor_++];
        f.timestamp_ns += shift;
        out.push_back(f);
    }
    ++window_index_;
    window_end_ns = end + shift;
    return true;
}

} // namespace bench
