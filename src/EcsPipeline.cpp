#include "SensorCommon.hpp"
#include <entt/entt.hpp>

#include <cstdio>
#include <vector>

namespace bench {

namespace {

// Compact 32-byte hot component: 2 entities fit cleanly in a single 64-byte cache line
struct HotSignalComponent {
    float    alpha          = 0.15f;
    float    filtered_value = 0.0f;
    float    peak_value     = 0.0f;
    uint32_t update_count   = 0;
    uint64_t last_ts_ns     = 0;
    uint8_t  status_flags   = 0;
};

// Isolated cold component: never touched in the real-time ingestion loop
struct ColdDiagnosticComponent {
    uint32_t     sensor_id = 0;
    ColdMetadata meta{};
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

            registry_.emplace<HotSignalComponent>(e);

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
        auto view = registry_.view<HotSignalComponent>();

        for (const auto& frame : frames) {
            DecodedSample s = decode_can_frame(frame, count);
            if (s.valid) {
                entt::entity target = entities_[s.sensor_idx];
                auto& hot = view.get<HotSignalComponent>(target);

                compute_sensor_step(
                    s.raw_value, s.status_flags, frame.timestamp_ns, hot.alpha,
                    hot.filtered_value, hot.peak_value, hot.last_ts_ns,
                    hot.update_count, hot.status_flags
                );
            }
        }
    }

    float get_filtered_value(uint32_t sensor_idx) const override {
        return registry_.get<HotSignalComponent>(entities_.at(sensor_idx)).filtered_value;
    }

    uint32_t get_update_count(uint32_t sensor_idx) const override {
        return registry_.get<HotSignalComponent>(entities_.at(sensor_idx)).update_count;
    }

private:
    entt::registry            registry_;
    std::vector<entt::entity> entities_;
};

} // namespace

std::unique_ptr<ISensorPipeline> make_ecs_entt_pipeline() {
    return std::make_unique<EcsEnttPipeline>();
}

} // namespace bench
