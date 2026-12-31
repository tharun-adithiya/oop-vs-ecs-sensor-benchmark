#pragma once

// Encoder side of the trace frame format, shared by sim/recorder and the tests.
// The decoder is decode_can_frame_fast in SignalTable.hpp: value = raw * scale + offset.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>

namespace bench {

/// Largest raw value the encoder emits; 0xFFFF is reserved for the injected fault.
constexpr uint16_t kMaxEncodedRaw = 0xFFFEu;

/// Nearest raw step for a finite value, clamped to [0, kMaxEncodedRaw].
inline uint16_t encode_raw(double value, double scale, double offset, bool* clamped = nullptr) noexcept {
    const double steps = std::round((value - offset) / scale);
    const double limited = std::clamp(steps, 0.0, static_cast<double>(kMaxEncodedRaw));
    if (clamped) *clamped = limited != steps;
    return static_cast<uint16_t>(limited);
}

/// Writes one candump line (with newline): dlc 8, raw little endian in bytes 0-1, rest zero.
inline int format_candump_line(char* out, std::size_t size, int64_t time_us, uint32_t can_id, uint16_t raw) noexcept {
    return std::snprintf(out, size, "(%lld.%06lld) vcan0 %03X#%02X%02X000000000000\n",
                         static_cast<long long>(time_us / 1'000'000), static_cast<long long>(time_us % 1'000'000),
                         can_id, raw & 0xFFu, raw >> 8);
}

} // namespace bench
