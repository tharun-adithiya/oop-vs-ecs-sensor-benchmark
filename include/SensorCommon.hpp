#pragma once
#include<memory>
#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace bench {

// Raw 16-byte Linux SocketCAN-compatible frame layout
struct alignas(16) CanFrame {
    uint64_t timestamp_ns;
    uint32_t can_id;      // Encodes target sensor index + message type
    uint8_t  dlc;
    uint8_t  pad[3];
    uint8_t  data[8];
};

// Decoded physical measurement extracted identically by all pipelines
struct DecodedSample {
    uint32_t sensor_idx;
    float    raw_value;
    uint8_t  status_flags;
    bool     valid;
};

// Shared stateless decoder: maps CAN IDs to sensor indices [0, num_sensors)
inline DecodedSample decode_can_frame(const CanFrame& frame, uint32_t num_sensors) noexcept {
    if (frame.dlc < 6 || num_sensors == 0) {
        return {0, 0.0f, 0, false};
    }

    uint16_t raw_u16 = 0;
    std::memcpy(&raw_u16, &frame.data[0], sizeof(uint16_t));

    uint8_t flags = frame.data[2];
    // Deterministic mapping of CAN arbitration ID to tracked sensor index
    uint32_t sensor_idx = frame.can_id % num_sensors;
    float physical_val  = static_cast<float>(raw_u16) * 0.0125f - 100.0f;

    return DecodedSample{sensor_idx, physical_val, flags, true};
}

// Shared stateless DSP update rule (bit-exact across OOP and ECS)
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

// Realistic cold diagnostic metadata present on every automotive sensor
// Rarely accessed during normal real-time ticks, but occupies memory inside OOP objects
struct ColdMetadata {
    char     hardware_tag[32];
    char     ecu_source_name[32];
    float    calibration_lut[16];     // 64 bytes
    uint64_t fault_timestamps[8];     // 64 bytes
    uint32_t dtc_error_codes[8];      // 32 bytes
    uint32_t total_fault_count;
};

// Abstract interface for every pipeline under test
class ISensorPipeline {
public:
    virtual ~ISensorPipeline() = default;
    virtual const char* name() const noexcept = 0;
    virtual void init(uint32_t num_sensors) = 0;
    virtual void process_batch(const std::vector<CanFrame>& frames) = 0;
    virtual float get_filtered_value(uint32_t sensor_idx) const = 0;
    virtual uint32_t get_update_count(uint32_t sensor_idx) const = 0;
};

// Deterministic CAN trace loader & synthetic generator (Iteration 1)
std::vector<CanFrame> load_candump_log(const std::string& filepath);
std::vector<CanFrame> generate_synthetic_can_trace(uint32_t num_sensors, uint32_t num_frames, uint64_t seed = 42);

// Factory constructors for pipelines (Iterations 2 & 3)
std::unique_ptr<ISensorPipeline> make_oop_contiguous_pipeline();
std::unique_ptr<ISensorPipeline> make_oop_polymorphic_pipeline();
std::unique_ptr<ISensorPipeline> make_ecs_entt_pipeline();

} // namespace bench
