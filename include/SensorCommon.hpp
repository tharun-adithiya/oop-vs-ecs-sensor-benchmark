#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace bench {

class SignalTable;

struct alignas(16) CanFrame {
    uint64_t timestamp_ns;
    uint32_t can_id;
    uint8_t  dlc;
    uint8_t  pad[3];
    uint8_t  data[8];
};

struct DecodedSample {
    uint32_t sensor_idx;
    float    raw_value;
    uint8_t  status_flags;
    bool     valid;
};

inline DecodedSample decode_can_frame(const CanFrame& frame, uint32_t num_sensors) noexcept {
    if (frame.dlc < 6 || num_sensors == 0) {
        return {0, 0.0f, 0, false};
    }

    uint16_t raw_u16 = 0;
    std::memcpy(&raw_u16, &frame.data[0], sizeof(uint16_t));

    uint8_t flags       = frame.data[2];
    uint32_t sensor_idx = frame.can_id % num_sensors;
    float physical_val  = static_cast<float>(raw_u16) * 0.0125f - 100.0f;

    return DecodedSample{sensor_idx, physical_val, flags, true};
}

// Exact 32-byte hot state block (2 sensors fit in one 64-byte L1 cache line)
struct HotSensorRecord {
    float    alpha          = 0.15f;
    float    filtered_value = 0.0f;
    float    peak_value     = 0.0f;
    float    fused_value    = 0.0f;
    uint64_t last_ts_ns     = 0;
    uint32_t update_count   = 0;
    uint8_t  status_flags   = 0;
    uint8_t  reserved[3]    = {0, 0, 0};
};
static_assert(sizeof(HotSensorRecord) == 32, "HotSensorRecord must be 32 bytes");

// Realistic cold diagnostic metadata (~256 bytes) rarely touched during real-time ticks
struct ColdMetadata {
    char     hardware_tag[32];
    char     ecu_source_name[32];
    float    calibration_lut[16];     // 64 bytes
    uint64_t fault_timestamps[8];     // 64 bytes
    uint32_t dtc_error_codes[8];      // 32 bytes
    uint32_t total_fault_count;
};

// Shared per-frame CAN update rule (bit-exact across all pipelines)
inline void compute_sensor_step(
    float raw_value,
    uint8_t flags,
    uint64_t timestamp_ns,
    float alpha,
    float& filtered_value,
    float& peak_value,
    uint64_t& last_timestamp_ns,
    uint32_t& update_count,
    uint8_t& status_flags
) noexcept {
    if (update_count == 0) {
        filtered_value = raw_value;
        peak_value     = raw_value;
    } else {
        filtered_value = alpha * raw_value + (1.0f - alpha) * filtered_value;
        if (raw_value > peak_value) {
            peak_value = raw_value;
        }
    }
    last_timestamp_ns = timestamp_ns;
    status_flags      = flags;
    ++update_count;
}

// Shared periodic linear system pass: writes fused estimate & staleness flag per sensor
inline void compute_fusion_tick_step(
    float filtered_value,
    float peak_value,
    uint64_t last_timestamp_ns,
    uint32_t update_count,
    uint8_t& status_flags,
    float& fused_value,
    uint64_t now_ns,
    uint64_t timeout_ns
) noexcept {
    if (update_count > 0 && (now_ns - last_timestamp_ns) > timeout_ns) {
        status_flags |= 0x80u;
    }
    fused_value = (filtered_value * 0.75f) + (peak_value * 0.25f);
}

// Shared branch-heavy multi-threshold anomaly & hysteresis state machine
inline void compute_branch_heavy_step(HotSensorRecord& h, uint64_t now_ns) noexcept {
    if (h.update_count == 0) {
        h.status_flags |= 0x01u;
        return;
    }

    const float spread = h.peak_value - h.filtered_value;

    // Branch 1: Upper saturation vs. under-range hysteresis
    if (h.filtered_value > 450.0f) {
        h.status_flags |= 0x02u;
        h.alpha = 0.30f;
    } else if (h.filtered_value < 50.0f) {
        h.status_flags |= 0x04u;
        h.alpha = 0.25f;
    } else {
        h.status_flags &= static_cast<uint8_t>(~0x06u);
        h.alpha = 0.15f;
    }

    // Branch 2: Transient spike detection
    if (spread > 180.0f && (h.update_count & 1u) != 0u) {
        h.fused_value = h.filtered_value * 0.90f + h.peak_value * 0.10f;
        h.status_flags |= 0x08u;
    } else if (spread < 25.0f) {
        h.fused_value = h.filtered_value;
        h.status_flags &= static_cast<uint8_t>(~0x08u);
    } else {
        h.fused_value = (h.filtered_value + h.peak_value) * 0.5f;
    }

    // Branch 3: Staleness watchdog
    if ((now_ns - h.last_ts_ns) > 1'000'000ULL) {
        h.status_flags |= 0x80u;
    }
}

// Deterministic uniform selection for component churn stress test
inline bool should_toggle_alert(uint32_t sensor_idx, uint32_t tick_idx, uint32_t churn_percent) noexcept {
    uint32_t hash = (sensor_idx * 2654435761u) ^ (tick_idx * 2246822519u);
    return (hash % 100u) < churn_percent;
}

class ISensorPipeline {
public:
    virtual ~ISensorPipeline() = default;
    virtual const char* name() const noexcept = 0;
    virtual const char* display_name() const noexcept { return name(); }
    virtual const char* legacy_name() const noexcept { return name(); }

    virtual void init(uint32_t num_sensors) = 0;
    virtual void init_with_table(const SignalTable& table) = 0;

    virtual void process_batch(const std::vector<CanFrame>& frames) = 0;
    virtual void run_fusion_tick(uint64_t now_ns, uint64_t timeout_ns) = 0;
    virtual void run_branch_heavy_tick(uint64_t now_ns) = 0;
    virtual uint64_t run_churn_tick(uint32_t churn_percent, uint32_t tick_idx) = 0;

    // Separated density-preserving churn phases (Amendment 4)
    virtual void init_churn_state(uint32_t density_percent, uint64_t seed = 42ULL) = 0;
    virtual void churn_toggle_phase(uint32_t churn_percent) = 0;
    virtual uint64_t churn_consume_phase() const = 0;

    virtual std::size_t bytes_per_entity() const noexcept { return 0; }
    virtual std::size_t working_set_bytes() const noexcept { return 0; }
    virtual std::size_t hot_working_set_bytes() const noexcept { return 0; }

    virtual float get_filtered_value(uint32_t sensor_idx) const = 0;
    virtual float get_fused_value(uint32_t sensor_idx) const = 0;
    virtual uint32_t get_update_count(uint32_t sensor_idx) const = 0;
    virtual uint8_t get_status_flags(uint32_t sensor_idx) const = 0;
};

std::vector<CanFrame> load_candump_log(const std::string& filepath);
std::vector<CanFrame> generate_synthetic_can_trace(uint32_t num_sensors, uint32_t num_frames, uint64_t seed = 42);

std::unique_ptr<ISensorPipeline> make_oop_polymorphic_pipeline();
std::unique_ptr<ISensorPipeline> make_oop_encapsulated_pipeline();
std::unique_ptr<ISensorPipeline> make_oop_hot_cold_pipeline();
std::unique_ptr<ISensorPipeline> make_manual_soa_index_list_pipeline();
std::unique_ptr<ISensorPipeline> make_manual_soa_bitset_pipeline();
std::unique_ptr<ISensorPipeline> make_ecs_entt_pipeline();
std::unique_ptr<ISensorPipeline> make_ecs_entt_flag_only_pipeline();
std::unique_ptr<ISensorPipeline> make_ecs_entt_owning_group_pipeline();
std::unique_ptr<ISensorPipeline> make_ecs_entt_view_get_pipeline();
std::unique_ptr<ISensorPipeline> make_ecs_entt_pool_get_pipeline();
std::unique_ptr<ISensorPipeline> make_ecs_entt_registry_get_pipeline();
std::unique_ptr<ISensorPipeline> make_ecs_entt_pool_each_pipeline();
std::unique_ptr<ISensorPipeline> make_ecs_entt_view_each_pipeline();
std::unique_ptr<ISensorPipeline> make_ecs_entt_raw_pages_pipeline();
std::unique_ptr<ISensorPipeline> make_pipeline_by_name(const std::string& name);

} // namespace bench
