#include "SensorCommon.hpp"
#include <entt/entt.hpp>

#include <cstdio>
#include <vector>

namespace bench {

namespace {

struct ColdDiagnosticComponent {
    uint32_t     sensor_id = 0;
    ColdMetadata meta{};
};

struct AlertStateComponent {
    uint32_t triggered_tick = 0;
};

class EcsEnttPipeline final : public ISensorPipeline {
public:
    const char* name() const noexcept override { return "ECS_EnTT"; }

    void init(uint32_t num_sensors) override {
        registry_.clear();
        entities_.clear();
        entities_.resize(num_sensors);

        for (uint32_t i = 0; i < num_sensors; ++i) {
            entt::entity e = registry_.create();
            entities_[i]   = e;

            registry_.emplace<HotSensorRecord>(e);

            auto& cold     = registry_.emplace<ColdDiagnosticComponent>(e);
            cold.sensor_id = i;
            std::snprintf(cold.meta.hardware_tag, sizeof(cold.meta.hardware_tag), "CAN_SENS_%05u", i);
            std::snprintf(cold.meta.ecu_source_name, sizeof(cold.meta.ecu_source_name), "ADAS_DOMAIN_CTRL_%u", i % 4);
            for (int k = 0; k < 16; ++k) {
                cold.meta.calibration_lut[k] = 1.0f + static_cast<float>(k) * 0.001f;
            }
        }
    }

    void process_batch(const std::vector<CanFrame>& frames) override {
        const auto count = static_cast<uint32_t>(entities_.size());
        auto view        = registry_.view<HotSignalComponentAlias>();

        for (const auto& frame : frames) {
            DecodedSample s = decode_can_frame(frame, count);
            if (s.valid) {
                entt::entity target = entities_[s.sensor_idx];
                auto& hot           = view.get<HotSensorRecord>(target);

                compute_sensor_step(
                    s.raw_value, s.status_flags, frame.timestamp_ns, hot.alpha,
                    hot.filtered_value, hot.peak_value, hot.last_ts_ns,
                    hot.update_count, hot.status_flags
                );
            }
        }
    }

    void run_fusion_tick(uint64_t now_ns, uint64_t timeout_ns) override {
        auto& pool = registry_.storage<HotSensorRecord>();
        for (auto& hot : pool) {
            compute_fusion_tick_step(
                hot.filtered_value, hot.peak_value, hot.last_ts_ns,
                hot.update_count, hot.status_flags, hot.fused_value, now_ns, timeout_ns
            );
        }
    }

    void run_branch_heavy_tick(uint64_t now_ns) override {
        auto& pool = registry_.storage<HotSensorRecord>();
        for (auto& hot : pool) {
            compute_branch_heavy_step(hot, now_ns);
        }
    }

    uint64_t run_churn_tick(uint32_t churn_percent, uint32_t tick_idx) override {
        const auto count = static_cast<uint32_t>(entities_.size());
        auto& hot_pool   = registry_.storage<HotSensorRecord>();

        for (uint32_t i = 0; i < count; ++i) {
            if (should_toggle_alert(i, tick_idx, churn_percent)) {
                entt::entity e = entities_[i];
                auto& hot      = hot_pool.get(e);
                if ((hot.status_flags & 0x40u) == 0u) {
                    hot.status_flags |= 0x40u;
                    registry_.emplace<AlertStateComponent>(e, AlertStateComponent{tick_idx});
                } else {
                    hot.status_flags &= static_cast<uint8_t>(~0x40u);
                    registry_.remove<AlertStateComponent>(e);
                }
            }
        }

        uint64_t checksum = 0;
        auto alert_view   = registry_.view<AlertStateComponent, HotSensorRecord>();
        for (auto [e, alert, hot] : alert_view.each()) {
            (void)e;
            (void)alert;
            checksum += hot.update_count;
        }
        return checksum;
    }

    float get_filtered_value(uint32_t sensor_idx) const override {
        return registry_.get<HotSensorRecord>(entities_.at(sensor_idx)).filtered_value;
    }

    float get_fused_value(uint32_t sensor_idx) const override {
        return registry_.get<HotSensorRecord>(entities_.at(sensor_idx)).fused_value;
    }

    uint32_t get_update_count(uint32_t sensor_idx) const override {
        return registry_.get<HotSensorRecord>(entities_.at(sensor_idx)).update_count;
    }

    uint8_t get_status_flags(uint32_t sensor_idx) const override {
        return registry_.get<HotSensorRecord>(entities_.at(sensor_idx)).status_flags;
    }

private:
    using HotSignalComponentAlias = HotSensorRecord;
    entt::registry            registry_;
    std::vector<entt::entity> entities_;
};

} // namespace

std::unique_ptr<ISensorPipeline> make_ecs_entt_pipeline() {
    return std::make_unique<EcsEnttPipeline>();
}

} // namespace bench
