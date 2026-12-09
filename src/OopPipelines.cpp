#include "SensorCommon.hpp"

#include <cstdio>
#include <memory>
#include <vector>

namespace bench {

namespace {

void init_cold_metadata(ColdMetadata& meta, uint32_t idx) {
    std::snprintf(meta.hardware_tag, sizeof(meta.hardware_tag), "CAN_SENS_%05u", idx);
    std::snprintf(meta.ecu_source_name, sizeof(meta.ecu_source_name), "ADAS_DOMAIN_CTRL_%u", idx % 4);
    for (int i = 0; i < 16; ++i) {
        meta.calibration_lut[i] = 1.0f + static_cast<float>(i) * 0.001f;
    }
    meta.total_fault_count = 0;
}

// -----------------------------------------------------------------------------
// Baseline A: Contiguous OOP Objects (std::vector<SensorObject>)
// Hot state and ColdMetadata are interleaved inside each ~288-byte object.
// -----------------------------------------------------------------------------
struct SensorObject {
    // Hot fields (touched every CAN frame)
    uint32_t sensor_id      = 0;
    float    alpha          = 0.15f;
    float    filtered_value = 0.0f;
    float    peak_value     = 0.0f;
    uint64_t last_ts_ns     = 0;
    uint32_t update_count   = 0;
    uint8_t  status_flags   = 0;

    // Cold fields (diagnostics & calibration, rarely read during hot loop)
    ColdMetadata meta{};

    void on_sample(float raw_val, uint8_t flags, uint64_t ts_ns) noexcept {
        compute_sensor_step(
            raw_val, flags, ts_ns, alpha,
            filtered_value, peak_value, last_ts_ns, update_count, status_flags
        );
    }
};

class OopContiguousPipeline final : public ISensorPipeline {
public:
    const char* name() const noexcept override { return "OOP_Contiguous"; }

    void init(uint32_t num_sensors) override {
        sensors_.clear();
        sensors_.resize(num_sensors);
        for (uint32_t i = 0; i < num_sensors; ++i) {
            sensors_[i].sensor_id = i;
            init_cold_metadata(sensors_[i].meta, i);
        }
    }

    void process_batch(const std::vector<CanFrame>& frames) override {
        const auto count = static_cast<uint32_t>(sensors_.size());
        for (const auto& frame : frames) {
            DecodedSample s = decode_can_frame(frame, count);
            if (s.valid) {
                sensors_[s.sensor_idx].on_sample(s.raw_value, s.status_flags, frame.timestamp_ns);
            }
        }
    }

    float get_filtered_value(uint32_t sensor_idx) const override {
        return sensors_.at(sensor_idx).filtered_value;
    }

    uint32_t get_update_count(uint32_t sensor_idx) const override {
        return sensors_.at(sensor_idx).update_count;
    }

private:
    std::vector<SensorObject> sensors_;
};

// -----------------------------------------------------------------------------
// Baseline B: Polymorphic Heap-Allocated OOP (std::vector<std::unique_ptr<ISensorNode>>)
// Models standard multi-sensor inheritance hierarchies with virtual dispatch.
// -----------------------------------------------------------------------------
class ISensorNode {
public:
    virtual ~ISensorNode() = default;
    virtual void on_sample(float raw_val, uint8_t flags, uint64_t ts_ns) noexcept = 0;
    virtual float filtered() const noexcept = 0;
    virtual uint32_t updates() const noexcept = 0;
};

class ConcreteCanSensorNode final : public ISensorNode {
public:
    explicit ConcreteCanSensorNode(uint32_t id) : sensor_id_(id) {
        init_cold_metadata(meta_, id);
    }

    void on_sample(float raw_val, uint8_t flags, uint64_t ts_ns) noexcept override {
        compute_sensor_step(
            raw_val, flags, ts_ns, alpha_,
            filtered_value_, peak_value_, last_ts_ns_, update_count_, status_flags_
        );
    }

    float filtered() const noexcept override { return filtered_value_; }
    uint32_t updates() const noexcept override { return update_count_; }

private:
    uint32_t     sensor_id_      = 0;
    float        alpha_          = 0.15f;
    float        filtered_value_ = 0.0f;
    float        peak_value_     = 0.0f;
    uint64_t     last_ts_ns_     = 0;
    uint32_t     update_count_   = 0;
    uint8_t      status_flags_   = 0;
    ColdMetadata meta_{};
};

class OopPolymorphicPipeline final : public ISensorPipeline {
public:
    const char* name() const noexcept override { return "OOP_Polymorphic"; }

    void init(uint32_t num_sensors) override {
        nodes_.clear();
        nodes_.reserve(num_sensors);
        for (uint32_t i = 0; i < num_sensors; ++i) {
            nodes_.push_back(std::make_unique<ConcreteCanSensorNode>(i));
        }
    }

    void process_batch(const std::vector<CanFrame>& frames) override {
        const auto count = static_cast<uint32_t>(nodes_.size());
        for (const auto& frame : frames) {
            DecodedSample s = decode_can_frame(frame, count);
            if (s.valid) {
                nodes_[s.sensor_idx]->on_sample(s.raw_value, s.status_flags, frame.timestamp_ns);
            }
        }
    }

    float get_filtered_value(uint32_t sensor_idx) const override {
        return nodes_.at(sensor_idx)->filtered();
    }

    uint32_t get_update_count(uint32_t sensor_idx) const override {
        return nodes_.at(sensor_idx)->updates();
    }

private:
    std::vector<std::unique_ptr<ISensorNode>> nodes_;
};

} // namespace

std::unique_ptr<ISensorPipeline> make_oop_contiguous_pipeline() {
    return std::make_unique<OopContiguousPipeline>();
}

std::unique_ptr<ISensorPipeline> make_oop_polymorphic_pipeline() {
    return std::make_unique<OopPolymorphicPipeline>();
}

} // namespace bench
