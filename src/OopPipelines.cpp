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
// Tier 1: Polymorphic Heap-Allocated OOP
// -----------------------------------------------------------------------------
class ISensorNode {
public:
    virtual ~ISensorNode() = default;
    virtual void on_sample(float raw_val, uint8_t flags, uint64_t ts_ns) noexcept = 0;
    virtual void on_fusion_tick(uint64_t now_ns, uint64_t timeout_ns) noexcept = 0;
    virtual void on_branch_tick(uint64_t now_ns) noexcept = 0;
    virtual void toggle_alert(uint32_t tick_idx) noexcept = 0;
    virtual bool is_alerted() const noexcept = 0;
    virtual float filtered() const noexcept = 0;
    virtual float fused() const noexcept = 0;
    virtual uint32_t updates() const noexcept = 0;
    virtual uint8_t flags() const noexcept = 0;
};

class ConcreteCanSensorNode final : public ISensorNode {
public:
    explicit ConcreteCanSensorNode(uint32_t id) : sensor_id_(id) {
        init_cold_metadata(meta_, id);
    }

    void on_sample(float raw_val, uint8_t flags, uint64_t ts_ns) noexcept override {
        compute_sensor_step(
            raw_val, flags, ts_ns, hot_.alpha,
            hot_.filtered_value, hot_.peak_value, hot_.last_ts_ns, hot_.update_count, hot_.status_flags
        );
    }

    void on_fusion_tick(uint64_t now_ns, uint64_t timeout_ns) noexcept override {
        compute_fusion_tick_step(
            hot_.filtered_value, hot_.peak_value, hot_.last_ts_ns, hot_.update_count,
            hot_.status_flags, hot_.fused_value, now_ns, timeout_ns
        );
    }

    void on_branch_tick(uint64_t now_ns) noexcept override {
        compute_branch_heavy_step(hot_, now_ns);
    }

    void toggle_alert(uint32_t tick_idx) noexcept override {
        hot_.status_flags ^= 0x40u;
        last_alert_tick_ = tick_idx;
    }

    bool is_alerted() const noexcept override { return (hot_.status_flags & 0x40u) != 0u; }
    float filtered() const noexcept override { return hot_.filtered_value; }
    float fused() const noexcept override { return hot_.fused_value; }
    uint32_t updates() const noexcept override { return hot_.update_count; }
    uint8_t flags() const noexcept override { return hot_.status_flags; }

private:
    uint32_t        sensor_id_       = 0;
    uint32_t        last_alert_tick_ = 0;
    HotSensorRecord hot_{};
    ColdMetadata    meta_{};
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

    void run_fusion_tick(uint64_t now_ns, uint64_t timeout_ns) override {
        for (auto& node : nodes_) {
            node->on_fusion_tick(now_ns, timeout_ns);
        }
    }

    void run_branch_heavy_tick(uint64_t now_ns) override {
        for (auto& node : nodes_) {
            node->on_branch_tick(now_ns);
        }
    }

    uint64_t run_churn_tick(uint32_t churn_percent, uint32_t tick_idx) override {
        const auto count = static_cast<uint32_t>(nodes_.size());
        for (uint32_t i = 0; i < count; ++i) {
            if (should_toggle_alert(i, tick_idx, churn_percent)) {
                nodes_[i]->toggle_alert(tick_idx);
            }
        }
        uint64_t checksum = 0;
        for (const auto& node : nodes_) {
            if (node->is_alerted()) {
                checksum += node->updates();
            }
        }
        return checksum;
    }

    float get_filtered_value(uint32_t sensor_idx) const override { return nodes_.at(sensor_idx)->filtered(); }
    float get_fused_value(uint32_t sensor_idx) const override { return nodes_.at(sensor_idx)->fused(); }
    uint32_t get_update_count(uint32_t sensor_idx) const override { return nodes_.at(sensor_idx)->updates(); }
    uint8_t get_status_flags(uint32_t sensor_idx) const override { return nodes_.at(sensor_idx)->flags(); }

private:
    std::vector<std::unique_ptr<ISensorNode>> nodes_;
};

// -----------------------------------------------------------------------------
// Tier 2: Value-Stored Encapsulated OOP (Contiguous AoS)
// -----------------------------------------------------------------------------
struct SensorObject {
    uint32_t        sensor_id       = 0;
    uint32_t        last_alert_tick = 0;
    HotSensorRecord hot{};
    ColdMetadata    meta{};

    void on_sample(float raw_val, uint8_t flags, uint64_t ts_ns) noexcept {
        compute_sensor_step(
            raw_val, flags, ts_ns, hot.alpha,
            hot.filtered_value, hot.peak_value, hot.last_ts_ns, hot.update_count, hot.status_flags
        );
    }

    void on_fusion_tick(uint64_t now_ns, uint64_t timeout_ns) noexcept {
        compute_fusion_tick_step(
            hot.filtered_value, hot.peak_value, hot.last_ts_ns, hot.update_count,
            hot.status_flags, hot.fused_value, now_ns, timeout_ns
        );
    }

    void on_branch_tick(uint64_t now_ns) noexcept {
        compute_branch_heavy_step(hot, now_ns);
    }
};

class OopEncapsulatedPipeline final : public ISensorPipeline {
public:
    const char* name() const noexcept override { return "OOP_Encapsulated"; }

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

    void run_fusion_tick(uint64_t now_ns, uint64_t timeout_ns) override {
        for (auto& sensor : sensors_) {
            sensor.on_fusion_tick(now_ns, timeout_ns);
        }
    }

    void run_branch_heavy_tick(uint64_t now_ns) override {
        for (auto& sensor : sensors_) {
            sensor.on_branch_tick(now_ns);
        }
    }

    uint64_t run_churn_tick(uint32_t churn_percent, uint32_t tick_idx) override {
        const auto count = static_cast<uint32_t>(sensors_.size());
        for (uint32_t i = 0; i < count; ++i) {
            if (should_toggle_alert(i, tick_idx, churn_percent)) {
                sensors_[i].hot.status_flags ^= 0x40u;
                sensors_[i].last_alert_tick = tick_idx;
            }
        }
        uint64_t checksum = 0;
        for (const auto& sensor : sensors_) {
            if ((sensor.hot.status_flags & 0x40u) != 0u) {
                checksum += sensor.hot.update_count;
            }
        }
        return checksum;
    }

    float get_filtered_value(uint32_t sensor_idx) const override { return sensors_.at(sensor_idx).hot.filtered_value; }
    float get_fused_value(uint32_t sensor_idx) const override { return sensors_.at(sensor_idx).hot.fused_value; }
    uint32_t get_update_count(uint32_t sensor_idx) const override { return sensors_.at(sensor_idx).hot.update_count; }
    uint8_t get_status_flags(uint32_t sensor_idx) const override { return sensors_.at(sensor_idx).hot.status_flags; }

private:
    std::vector<SensorObject> sensors_;
};

// -----------------------------------------------------------------------------
// Tier 3: Manual Hot/Cold Split C++ (Steelman baseline without ECS framework)
// -----------------------------------------------------------------------------
class OopHotColdPipeline final : public ISensorPipeline {
public:
    const char* name() const noexcept override { return "OOP_HotColdSplit"; }

    void init(uint32_t num_sensors) override {
        hot_.clear();
        cold_.clear();
        alert_ticks_.clear();
        hot_.resize(num_sensors);
        cold_.resize(num_sensors);
        alert_ticks_.resize(num_sensors, 0);
        for (uint32_t i = 0; i < num_sensors; ++i) {
            init_cold_metadata(cold_[i], i);
        }
    }

    void process_batch(const std::vector<CanFrame>& frames) override {
        const auto count = static_cast<uint32_t>(hot_.size());
        for (const auto& frame : frames) {
            DecodedSample s = decode_can_frame(frame, count);
            if (s.valid) {
                auto& h = hot_[s.sensor_idx];
                compute_sensor_step(
                    s.raw_value, s.status_flags, frame.timestamp_ns, h.alpha,
                    h.filtered_value, h.peak_value, h.last_ts_ns, h.update_count, h.status_flags
                );
            }
        }
    }

    void run_fusion_tick(uint64_t now_ns, uint64_t timeout_ns) override {
        for (auto& h : hot_) {
            compute_fusion_tick_step(
                h.filtered_value, h.peak_value, h.last_ts_ns, h.update_count,
                h.status_flags, h.fused_value, now_ns, timeout_ns
            );
        }
    }

    void run_branch_heavy_tick(uint64_t now_ns) override {
        for (auto& h : hot_) {
            compute_branch_heavy_step(h, now_ns);
        }
    }

    uint64_t run_churn_tick(uint32_t churn_percent, uint32_t tick_idx) override {
        const auto count = static_cast<uint32_t>(hot_.size());
        for (uint32_t i = 0; i < count; ++i) {
            if (should_toggle_alert(i, tick_idx, churn_percent)) {
                hot_[i].status_flags ^= 0x40u;
                alert_ticks_[i] = tick_idx;
            }
        }
        uint64_t checksum = 0;
        for (const auto& h : hot_) {
            if ((h.status_flags & 0x40u) != 0u) {
                checksum += h.update_count;
            }
        }
        return checksum;
    }

    float get_filtered_value(uint32_t sensor_idx) const override { return hot_.at(sensor_idx).filtered_value; }
    float get_fused_value(uint32_t sensor_idx) const override { return hot_.at(sensor_idx).fused_value; }
    uint32_t get_update_count(uint32_t sensor_idx) const override { return hot_.at(sensor_idx).update_count; }
    uint8_t get_status_flags(uint32_t sensor_idx) const override { return hot_.at(sensor_idx).status_flags; }

private:
    std::vector<HotSensorRecord> hot_;
    std::vector<ColdMetadata>    cold_;
    std::vector<uint32_t>        alert_ticks_;
};

} // namespace

std::unique_ptr<ISensorPipeline> make_oop_polymorphic_pipeline() {
    return std::make_unique<OopPolymorphicPipeline>();
}

std::unique_ptr<ISensorPipeline> make_oop_encapsulated_pipeline() {
    return std::make_unique<OopEncapsulatedPipeline>();
}

std::unique_ptr<ISensorPipeline> make_oop_hot_cold_pipeline() {
    return std::make_unique<OopHotColdPipeline>();
}

} // namespace bench
