#pragma once

#include "SensorCommon.hpp"

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace bench {

enum class IdMappingMode {
    Dense,
    Sparse
};

inline const char* to_string(IdMappingMode mode) noexcept {
    return mode == IdMappingMode::Dense ? "dense_id" : "sparse_id";
}

struct SignalEntry {
    uint32_t can_id    = 0;
    uint32_t dense_idx = 0;
    uint16_t period_ms = 10;
    float    scale     = 0.0125f;
    float    offset    = -100.0f;
};

/**
 * @brief Transport-agnostic CAN-ID -> dense channel index lookup table.
 *
 * Uses a preallocated power-of-2 open-addressed flat hash table so all
 * pipelines execute the exact same O(1) mapping policy with zero steady-state
 * allocations.
 */
class SignalTable {
public:
    static constexpr uint32_t kEmptyCanId = 0xFFFFFFFFu;

    SignalTable() = default;

    static SignalTable from_yaml(const std::string& yaml_path);
    /// CAN ID distance between two copies made by replicate().
    static constexpr uint32_t kReplicaIdStride = 0x800u;

    /// R copies of base (11-bit IDs): copy k has CAN ID id + k * kReplicaIdStride
    /// (29-bit IDs from copy 1 on) and dense index k * base.size() + i.
    /// default_encoding gives every entry SignalEntry's default scale and offset.
    static SignalTable replicate(const SignalTable& base, uint32_t copies, bool default_encoding = false);

    static SignalTable make_synthetic(
        uint32_t num_channels,
        IdMappingMode mode = IdMappingMode::Dense,
        uint64_t seed = 42
    );

    uint32_t size() const noexcept { return static_cast<uint32_t>(entries_.size()); }
    bool empty() const noexcept { return entries_.empty(); }
    IdMappingMode mode() const noexcept { return mode_; }
    const std::vector<SignalEntry>& entries() const noexcept { return entries_; }

    const SignalEntry* lookup(uint32_t can_id) const noexcept {
        if (table_.empty() || can_id == kEmptyCanId) {
            return nullptr;
        }
        uint32_t pos = hash_can_id(can_id) & mask_;
        while (true) {
            const Slot& s = table_[pos];
            if (s.can_id == can_id) {
                return &entries_[s.entry_idx];
            }
            if (s.can_id == kEmptyCanId) {
                return nullptr;
            }
            pos = (pos + 1u) & mask_;
        }
    }

    std::size_t lookup_table_bytes() const noexcept {
        return table_.size() * sizeof(Slot) + entries_.size() * sizeof(SignalEntry);
    }

private:
    struct Slot {
        uint32_t can_id    = kEmptyCanId;
        uint32_t entry_idx = 0;
    };

    static inline uint32_t hash_can_id(uint32_t x) noexcept {
        // Murmur3 32-bit finalizer for uniform distribution of sequential & sparse IDs
        x ^= x >> 16;
        x *= 0x85ebca6bu;
        x ^= x >> 13;
        x *= 0xc2b2ae35u;
        x ^= x >> 16;
        return x;
    }

    void build_index();

    IdMappingMode            mode_ = IdMappingMode::Dense;
    std::vector<SignalEntry> entries_;
    std::vector<Slot>        table_;
    uint32_t                 mask_ = 0;
};

inline bool decode_can_frame_fast(
    const CanFrame& frame,
    const SignalTable& table,
    uint32_t& out_sensor_idx,
    float& out_physical_val,
    uint8_t& out_flags
) noexcept {
    if (frame.dlc < 6) {
        return false;
    }
    const SignalEntry* entry = table.lookup(frame.can_id);
    if (!entry) {
        return false;
    }

    uint16_t raw_u16 = 0;
    std::memcpy(&raw_u16, &frame.data[0], sizeof(uint16_t));

    out_sensor_idx   = entry->dense_idx;
    out_physical_val = static_cast<float>(raw_u16) * entry->scale + entry->offset;
    out_flags        = frame.data[2];
    return true;
}

inline DecodedSample decode_can_frame(const CanFrame& frame, const SignalTable& table) noexcept {
    DecodedSample out{};
    out.valid = decode_can_frame_fast(frame, table, out.sensor_idx, out.raw_value, out.status_flags);
    return out;
}

inline bool decode_can_frame_legacy_fast(
    const CanFrame& frame,
    uint32_t num_sensors,
    uint32_t& out_sensor_idx,
    float& out_physical_val,
    uint8_t& out_flags
) noexcept {
    if (frame.dlc < 6 || num_sensors == 0) {
        return false;
    }

    uint16_t raw_u16 = 0;
    std::memcpy(&raw_u16, &frame.data[0], sizeof(uint16_t));

    out_flags        = frame.data[2];
    out_sensor_idx   = frame.can_id % num_sensors;
    out_physical_val = static_cast<float>(raw_u16) * 0.0125f - 100.0f;
    return true;
}

} // namespace bench
