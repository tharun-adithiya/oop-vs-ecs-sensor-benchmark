#include "SensorCommon.hpp"
#include "bench/ChurnSchedule.hpp"
#include "bench/SignalTable.hpp"
#include <entt/entt.hpp>

#include <cstdio>
#include <stdexcept>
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

enum class EcsChurnMode {
    TagAddRemove,
    FlagOnly,
    OwningGroup
};

enum class EcsIngestAccess {
    ViewGet,
    CachedPoolGet,
    RegistryGet
};

enum class EcsFusionIter {
    RangeFor,
    PoolEach,
    ViewEach,
    RawPages
};

// Headline idiomatic path uses CachedPoolGet (auto& pool = *hot_pool_; pool.get(e)).
template <EcsChurnMode Mode,
          EcsIngestAccess IngestAccess = EcsIngestAccess::CachedPoolGet,
          EcsFusionIter FusionIter = EcsFusionIter::RangeFor>
class EcsEnttPipeline final : public ISensorPipeline {
public:
    const char* name() const noexcept override {
        if constexpr (FusionIter == EcsFusionIter::PoolEach)        return "ECS_EnTT_PoolEach";
        if constexpr (FusionIter == EcsFusionIter::ViewEach)        return "ECS_EnTT_ViewEach";
        if constexpr (FusionIter == EcsFusionIter::RawPages)        return "ECS_EnTT_RawPages";
        if constexpr (IngestAccess == EcsIngestAccess::ViewGet)     return "ECS_EnTT_ViewGet";
        if constexpr (IngestAccess == EcsIngestAccess::RegistryGet) return "ECS_EnTT_RegistryGet";
        if constexpr (Mode == EcsChurnMode::TagAddRemove)           return "ECS_EnTT";
        if constexpr (Mode == EcsChurnMode::FlagOnly)               return "ECS_EnTT_FlagOnly";
        if constexpr (Mode == EcsChurnMode::OwningGroup)            return "ECS_EnTT_OwningGroup";
    }

    const char* display_name() const noexcept override {
        if constexpr (FusionIter == EcsFusionIter::PoolEach)        return "ECS (EnTT pool.each)";
        if constexpr (FusionIter == EcsFusionIter::ViewEach)        return "ECS (EnTT view.each)";
        if constexpr (FusionIter == EcsFusionIter::RawPages)        return "ECS (EnTT pool.raw pages)";
        if constexpr (IngestAccess == EcsIngestAccess::ViewGet)     return "ECS (EnTT view::get)";
        if constexpr (IngestAccess == EcsIngestAccess::RegistryGet) return "ECS (EnTT registry::get)";
        if constexpr (Mode == EcsChurnMode::TagAddRemove)           return "ECS (EnTT Tag)";
        if constexpr (Mode == EcsChurnMode::FlagOnly)               return "ECS (EnTT Flag-Only)";
        if constexpr (Mode == EcsChurnMode::OwningGroup)            return "ECS (EnTT Owning Group)";
    }

    void init(uint32_t num_sensors) override {
        use_table_ = false;
        init_entities(num_sensors);
    }

    void init_with_table(const SignalTable& table) override {
        table_     = table;
        use_table_ = true;
        init_entities(table.size());
    }

    void process_batch(const std::vector<CanFrame>& frames) override {
        if (use_table_) {
            process_batch_table(frames);
        } else {
            process_batch_legacy(frames);
        }
    }

    void run_fusion_tick(uint64_t now_ns, uint64_t timeout_ns) override {
        auto& pool = *hot_pool_;
        if constexpr (FusionIter == EcsFusionIter::RangeFor) {
            for (auto& hot : pool) {
                compute_fusion_tick_step(
                    hot.filtered_value, hot.peak_value, hot.last_ts_ns,
                    hot.update_count, hot.status_flags, hot.fused_value, now_ns, timeout_ns
                );
            }
        } else if constexpr (FusionIter == EcsFusionIter::PoolEach) {
            for (auto [e, hot] : pool.each()) {
                (void)e;
                compute_fusion_tick_step(
                    hot.filtered_value, hot.peak_value, hot.last_ts_ns,
                    hot.update_count, hot.status_flags, hot.fused_value, now_ns, timeout_ns
                );
            }
        } else if constexpr (FusionIter == EcsFusionIter::ViewEach) {
            auto v = registry_.view<HotSensorRecord>();
            v.each([now_ns, timeout_ns](HotSensorRecord& hot) {
                compute_fusion_tick_step(
                    hot.filtered_value, hot.peak_value, hot.last_ts_ns,
                    hot.update_count, hot.status_flags, hot.fused_value, now_ns, timeout_ns
                );
            });
        } else if constexpr (FusionIter == EcsFusionIter::RawPages) {
            constexpr std::size_t kPageSize = entt::component_traits<HotSensorRecord>::page_size;
            std::size_t remaining = pool.size();
            HotSensorRecord* const* pages = pool.raw();
            for (std::size_t p = 0; remaining > 0; ++p) {
                const std::size_t chunk = remaining < kPageSize ? remaining : kPageSize;
                HotSensorRecord* ptr = pages[p];
                for (std::size_t i = 0; i < chunk; ++i) {
                    auto& hot = ptr[i];
                    compute_fusion_tick_step(
                        hot.filtered_value, hot.peak_value, hot.last_ts_ns,
                        hot.update_count, hot.status_flags, hot.fused_value, now_ns, timeout_ns
                    );
                }
                remaining -= chunk;
            }
        }
    }

    void run_branch_heavy_tick(uint64_t now_ns) override {
        auto& pool = *hot_pool_;
        if constexpr (FusionIter == EcsFusionIter::RawPages) {
            constexpr std::size_t kPageSize = entt::component_traits<HotSensorRecord>::page_size;
            std::size_t remaining = pool.size();
            HotSensorRecord* const* pages = pool.raw();
            for (std::size_t p = 0; remaining > 0; ++p) {
                const std::size_t chunk = remaining < kPageSize ? remaining : kPageSize;
                HotSensorRecord* ptr = pages[p];
                for (std::size_t i = 0; i < chunk; ++i) {
                    compute_branch_heavy_step(ptr[i], now_ns);
                }
                remaining -= chunk;
            }
        } else {
            for (auto& hot : pool) {
                compute_branch_heavy_step(hot, now_ns);
            }
        }
    }

    uint64_t run_churn_tick(uint32_t churn_percent, uint32_t tick_idx) override {
        const auto count = static_cast<uint32_t>(entities_.size());
        auto& hot_pool   = registry_.storage<HotSensorRecord>();

        for (uint32_t i = 0; i < count; ++i) {
            if (should_toggle_alert(i, tick_idx, churn_percent)) {
                const entt::entity e = entities_[i];
                auto& hot = hot_pool.get(e);
                const bool currently_active = (hot.status_flags & 0x40u) != 0u;
                set_alert_state(i, !currently_active, tick_idx);
            }
        }
        return churn_consume_phase();
    }

    void init_churn_state(uint32_t density_percent, uint64_t seed) override {
        churn_tick_ = 0;
        auto& hot_pool = registry_.storage<HotSensorRecord>();
        for (auto& hot : hot_pool) {
            hot.status_flags &= static_cast<uint8_t>(~0x40u);
        }
        if constexpr (Mode != EcsChurnMode::FlagOnly) {
            registry_.clear<AlertStateComponent>();
        }

        churn_.reset(static_cast<uint32_t>(entities_.size()), density_percent, seed, [&](uint32_t idx) {
            set_alert_state(idx, true, 0u);
        });
    }

    void churn_toggle_phase(uint32_t churn_percent) override {
        const uint32_t tick = ++churn_tick_;
        churn_.step(
            churn_percent,
            [&](uint32_t off_idx) { set_alert_state(off_idx, false, tick); },
            [&](uint32_t on_idx)  { set_alert_state(on_idx, true, tick); }
        );
    }

    uint64_t churn_consume_phase() const override {
        uint64_t checksum = 0;
        if constexpr (Mode == EcsChurnMode::FlagOnly) {
            const auto* hot_pool = registry_.storage<HotSensorRecord>();
            if (hot_pool) {
                for (const auto& hot : *hot_pool) {
                    if ((hot.status_flags & 0x40u) != 0u) {
                        checksum += hot.update_count;
                    }
                }
            }
        } else if constexpr (Mode == EcsChurnMode::TagAddRemove) {
            const auto alert_view = registry_.view<const AlertStateComponent, const HotSensorRecord>();
            for (auto [e, alert, hot] : alert_view.each()) {
                (void)e;
                (void)alert;
                checksum += hot.update_count;
            }
        } else if constexpr (Mode == EcsChurnMode::OwningGroup) {
            // Note: EnTT owning group handles are obtained from non-const registry_
            auto& reg = const_cast<entt::registry&>(registry_);
            const auto grp = reg.group<AlertStateComponent, HotSensorRecord>();
            for (auto [e, alert, hot] : grp.each()) {
                (void)e;
                (void)alert;
                checksum += hot.update_count;
            }
        }
        return checksum;
    }

    std::size_t bytes_per_entity() const noexcept override {
        // entities_ slot (4B) + EnTT entity slot (4B) + Hot (32B + 4B sparse) + Cold (240B + 4B sparse)
        std::size_t b = sizeof(entt::entity) * 2 + sizeof(HotSensorRecord) +
                        sizeof(ColdDiagnosticComponent) + sizeof(entt::entity) * 2;
        if constexpr (Mode != EcsChurnMode::FlagOnly) {
            b += sizeof(AlertStateComponent) + sizeof(entt::entity);
        }
        return b;
    }

    std::size_t working_set_bytes() const noexcept override {
        return entities_.size() * bytes_per_entity();
    }

    std::size_t hot_working_set_bytes() const noexcept override {
        return entities_.size() * (sizeof(HotSensorRecord) + sizeof(entt::entity));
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
    [[gnu::noinline]] void process_batch_table(const std::vector<CanFrame>& frames) {
        uint32_t idx = 0;
        float val = 0.0f;
        uint8_t flags = 0;
        if constexpr (IngestAccess == EcsIngestAccess::ViewGet) {
            auto view = registry_.view<HotSensorRecord>();
            for (const auto& frame : frames) {
                if (decode_can_frame_fast(frame, table_, idx, val, flags)) {
                    auto& hot = view.get<HotSensorRecord>(entities_[idx]);
                    compute_sensor_step(
                        val, flags, frame.timestamp_ns, hot.alpha,
                        hot.filtered_value, hot.peak_value, hot.last_ts_ns,
                        hot.update_count, hot.status_flags
                    );
                }
            }
        } else if constexpr (IngestAccess == EcsIngestAccess::CachedPoolGet) {
            auto& pool = *hot_pool_;
            for (const auto& frame : frames) {
                if (decode_can_frame_fast(frame, table_, idx, val, flags)) {
                    auto& hot = pool.get(entities_[idx]);
                    compute_sensor_step(
                        val, flags, frame.timestamp_ns, hot.alpha,
                        hot.filtered_value, hot.peak_value, hot.last_ts_ns,
                        hot.update_count, hot.status_flags
                    );
                }
            }
        } else {
            for (const auto& frame : frames) {
                if (decode_can_frame_fast(frame, table_, idx, val, flags)) {
                    auto& hot = registry_.get<HotSensorRecord>(entities_[idx]);
                    compute_sensor_step(
                        val, flags, frame.timestamp_ns, hot.alpha,
                        hot.filtered_value, hot.peak_value, hot.last_ts_ns,
                        hot.update_count, hot.status_flags
                    );
                }
            }
        }
    }

    [[gnu::noinline]] void process_batch_legacy(const std::vector<CanFrame>& frames) {
        const auto count = static_cast<uint32_t>(entities_.size());
        uint32_t idx = 0;
        float val = 0.0f;
        uint8_t flags = 0;
        if constexpr (IngestAccess == EcsIngestAccess::ViewGet) {
            auto view = registry_.view<HotSensorRecord>();
            for (const auto& frame : frames) {
                if (decode_can_frame_legacy_fast(frame, count, idx, val, flags)) {
                    auto& hot = view.get<HotSensorRecord>(entities_[idx]);
                    compute_sensor_step(
                        val, flags, frame.timestamp_ns, hot.alpha,
                        hot.filtered_value, hot.peak_value, hot.last_ts_ns,
                        hot.update_count, hot.status_flags
                    );
                }
            }
        } else if constexpr (IngestAccess == EcsIngestAccess::CachedPoolGet) {
            auto& pool = *hot_pool_;
            for (const auto& frame : frames) {
                if (decode_can_frame_legacy_fast(frame, count, idx, val, flags)) {
                    auto& hot = pool.get(entities_[idx]);
                    compute_sensor_step(
                        val, flags, frame.timestamp_ns, hot.alpha,
                        hot.filtered_value, hot.peak_value, hot.last_ts_ns,
                        hot.update_count, hot.status_flags
                    );
                }
            }
        } else {
            for (const auto& frame : frames) {
                if (decode_can_frame_legacy_fast(frame, count, idx, val, flags)) {
                    auto& hot = registry_.get<HotSensorRecord>(entities_[idx]);
                    compute_sensor_step(
                        val, flags, frame.timestamp_ns, hot.alpha,
                        hot.filtered_value, hot.peak_value, hot.last_ts_ns,
                        hot.update_count, hot.status_flags
                    );
                }
            }
        }
    }

    void init_entities(uint32_t num_sensors) {
        registry_.clear();
        entities_.clear();
        entities_.resize(num_sensors);

        hot_pool_ = &registry_.storage<HotSensorRecord>();
        hot_pool_->reserve(num_sensors);
        registry_.storage<ColdDiagnosticComponent>().reserve(num_sensors);

        for (uint32_t i = 0; i < num_sensors; ++i) {
            const entt::entity e = registry_.create();
            entities_[i] = e;

            registry_.emplace<HotSensorRecord>(e);

            auto& cold = registry_.emplace<ColdDiagnosticComponent>(e);
            cold.sensor_id = i;
            std::snprintf(cold.meta.hardware_tag, sizeof(cold.meta.hardware_tag), "CAN_SENS_%05u", i);
            std::snprintf(cold.meta.ecu_source_name, sizeof(cold.meta.ecu_source_name), "ADAS_DOMAIN_CTRL_%u", i % 4);
            for (int k = 0; k < 16; ++k) {
                cold.meta.calibration_lut[k] = 1.0f + static_cast<float>(k) * 0.001f;
            }
        }

        // Pre-warm AlertStateComponent sparse pages (keeps steady_allocs == 0;
        // documented in METHODOLOGY.md as hiding allocator latency).
        if constexpr (Mode != EcsChurnMode::FlagOnly) {
            auto& alert_pool = registry_.storage<AlertStateComponent>();
            alert_pool.reserve(num_sensors);
            for (uint32_t i = 0; i < num_sensors; ++i) {
                alert_pool.emplace(entities_[i], AlertStateComponent{0u});
            }
            alert_pool.clear();
            if constexpr (Mode == EcsChurnMode::OwningGroup) {
                (void)registry_.group<AlertStateComponent, HotSensorRecord>();
            }
        }
        churn_tick_ = 0;
    }

    inline void set_alert_state(uint32_t idx, bool active, uint32_t tick_idx) {
        const entt::entity e = entities_[idx];
        auto& hot = registry_.storage<HotSensorRecord>().get(e);
        if (active) {
            hot.status_flags |= 0x40u;
            if constexpr (Mode != EcsChurnMode::FlagOnly) {
                registry_.emplace<AlertStateComponent>(e, AlertStateComponent{tick_idx});
            }
        } else {
            hot.status_flags &= static_cast<uint8_t>(~0x40u);
            if constexpr (Mode != EcsChurnMode::FlagOnly) {
                registry_.remove<AlertStateComponent>(e);
            }
        }
    }

    entt::registry            registry_;
    entt::storage_for_t<HotSensorRecord>* hot_pool_ = nullptr;
    std::vector<entt::entity> entities_;
    SignalTable               table_;
    bool                      use_table_  = false;
    ChurnSchedule             churn_;
    uint32_t                  churn_tick_ = 0;
};

} // namespace

std::unique_ptr<ISensorPipeline> make_ecs_entt_pipeline() {
    return std::make_unique<EcsEnttPipeline<EcsChurnMode::TagAddRemove>>();
}

std::unique_ptr<ISensorPipeline> make_ecs_entt_flag_only_pipeline() {
    return std::make_unique<EcsEnttPipeline<EcsChurnMode::FlagOnly>>();
}

std::unique_ptr<ISensorPipeline> make_ecs_entt_owning_group_pipeline() {
    return std::make_unique<EcsEnttPipeline<EcsChurnMode::OwningGroup>>();
}

std::unique_ptr<ISensorPipeline> make_ecs_entt_view_get_pipeline() {
    return std::make_unique<EcsEnttPipeline<EcsChurnMode::TagAddRemove, EcsIngestAccess::ViewGet>>();
}

std::unique_ptr<ISensorPipeline> make_ecs_entt_pool_get_pipeline() {
    return std::make_unique<EcsEnttPipeline<EcsChurnMode::TagAddRemove, EcsIngestAccess::CachedPoolGet>>();
}

std::unique_ptr<ISensorPipeline> make_ecs_entt_registry_get_pipeline() {
    return std::make_unique<EcsEnttPipeline<EcsChurnMode::TagAddRemove, EcsIngestAccess::RegistryGet>>();
}

std::unique_ptr<ISensorPipeline> make_ecs_entt_pool_each_pipeline() {
    return std::make_unique<EcsEnttPipeline<EcsChurnMode::TagAddRemove, EcsIngestAccess::CachedPoolGet, EcsFusionIter::PoolEach>>();
}

std::unique_ptr<ISensorPipeline> make_ecs_entt_view_each_pipeline() {
    return std::make_unique<EcsEnttPipeline<EcsChurnMode::TagAddRemove, EcsIngestAccess::CachedPoolGet, EcsFusionIter::ViewEach>>();
}

std::unique_ptr<ISensorPipeline> make_ecs_entt_raw_pages_pipeline() {
    return std::make_unique<EcsEnttPipeline<EcsChurnMode::TagAddRemove, EcsIngestAccess::CachedPoolGet, EcsFusionIter::RawPages>>();
}

std::unique_ptr<ISensorPipeline> make_pipeline_by_name(const std::string& name) {
    if (name == "OOP_Polymorphic" || name == "poly")             return make_oop_polymorphic_pipeline();
    if (name == "OOP_Encapsulated" || name == "encap")           return make_oop_encapsulated_pipeline();
    if (name == "Manual_SoA_HotCold" || name == "OOP_HotColdSplit" || name == "manual")
        return make_oop_hot_cold_pipeline();
    if (name == "Manual_SoA_IndexList")                          return make_manual_soa_index_list_pipeline();
    if (name == "Manual_SoA_Bitset")                             return make_manual_soa_bitset_pipeline();
    if (name == "ECS_EnTT" || name == "ECS_EnTT_Tag" || name == "ecs")
        return make_ecs_entt_pipeline();
    if (name == "ECS_EnTT_FlagOnly")                             return make_ecs_entt_flag_only_pipeline();
    if (name == "ECS_EnTT_OwningGroup")                          return make_ecs_entt_owning_group_pipeline();
    if (name == "ECS_EnTT_ViewGet")                              return make_ecs_entt_view_get_pipeline();
    if (name == "ECS_EnTT_PoolGet")                              return make_ecs_entt_pool_get_pipeline();
    if (name == "ECS_EnTT_RegistryGet")                          return make_ecs_entt_registry_get_pipeline();
    if (name == "ECS_EnTT_PoolEach")                             return make_ecs_entt_pool_each_pipeline();
    if (name == "ECS_EnTT_ViewEach")                             return make_ecs_entt_view_each_pipeline();
    if (name == "ECS_EnTT_RawPages")                             return make_ecs_entt_raw_pages_pipeline();
    throw std::invalid_argument("Unknown pipeline name: " + name);
}

} // namespace bench
