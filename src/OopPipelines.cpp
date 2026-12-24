#include "SensorCommon.hpp"
#include "bench/ChurnSchedule.hpp"
#include "bench/SignalTable.hpp"

#include <bit>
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
    virtual void set_alert(bool active, uint32_t tick_idx) noexcept = 0;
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

    void set_alert(bool active, uint32_t tick_idx) noexcept override {
        if (active) {
            hot_.status_flags |= 0x40u;
        } else {
            hot_.status_flags &= static_cast<uint8_t>(~0x40u);
        }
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
    const char* display_name() const noexcept override { return "OOP Polymorphic (unique_ptr)"; }

    void init(uint32_t num_sensors) override {
        use_table_ = false;
        init_nodes(num_sensors);
    }

    void init_with_table(const SignalTable& table) override {
        table_     = table;
        use_table_ = true;
        init_nodes(table.size());
    }

    void process_batch(const std::vector<CanFrame>& frames) override {
        if (use_table_) {
            uint32_t idx = 0;
            float val = 0.0f;
            uint8_t flags = 0;
            for (const auto& frame : frames) {
                if (decode_can_frame_fast(frame, table_, idx, val, flags)) {
                    nodes_[idx]->on_sample(val, flags, frame.timestamp_ns);
                }
            }
        } else {
            const auto count = static_cast<uint32_t>(nodes_.size());
            uint32_t idx = 0;
            float val = 0.0f;
            uint8_t flags = 0;
            for (const auto& frame : frames) {
                if (decode_can_frame_legacy_fast(frame, count, idx, val, flags)) {
                    nodes_[idx]->on_sample(val, flags, frame.timestamp_ns);
                }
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
        return churn_consume_phase();
    }

    void init_churn_state(uint32_t density_percent, uint64_t seed) override {
        churn_tick_ = 0;
        for (auto& node : nodes_) {
            node->set_alert(false, 0);
        }
        churn_.reset(static_cast<uint32_t>(nodes_.size()), density_percent, seed, [&](uint32_t idx) {
            nodes_[idx]->set_alert(true, 0);
        });
    }

    void churn_toggle_phase(uint32_t churn_percent) override {
        const uint32_t tick = ++churn_tick_;
        churn_.step(
            churn_percent,
            [&](uint32_t off_idx) { nodes_[off_idx]->set_alert(false, tick); },
            [&](uint32_t on_idx)  { nodes_[on_idx]->set_alert(true, tick); }
        );
    }

    uint64_t churn_consume_phase() const override {
        uint64_t checksum = 0;
        for (const auto& node : nodes_) {
            if (node->is_alerted()) {
                checksum += node->updates();
            }
        }
        return checksum;
    }

    std::size_t bytes_per_entity() const noexcept override {
        return sizeof(ConcreteCanSensorNode) + sizeof(std::unique_ptr<ISensorNode>);
    }
    std::size_t working_set_bytes() const noexcept override {
        return nodes_.size() * bytes_per_entity();
    }
    std::size_t hot_working_set_bytes() const noexcept override {
        return working_set_bytes();
    }

    float get_filtered_value(uint32_t sensor_idx) const override { return nodes_.at(sensor_idx)->filtered(); }
    float get_fused_value(uint32_t sensor_idx) const override { return nodes_.at(sensor_idx)->fused(); }
    uint32_t get_update_count(uint32_t sensor_idx) const override { return nodes_.at(sensor_idx)->updates(); }
    uint8_t get_status_flags(uint32_t sensor_idx) const override { return nodes_.at(sensor_idx)->flags(); }

private:
    void init_nodes(uint32_t num_sensors) {
        nodes_.clear();
        nodes_.reserve(num_sensors);
        for (uint32_t i = 0; i < num_sensors; ++i) {
            nodes_.push_back(std::make_unique<ConcreteCanSensorNode>(i));
        }
        churn_tick_ = 0;
    }

    std::vector<std::unique_ptr<ISensorNode>> nodes_;
    SignalTable   table_;
    bool          use_table_  = false;
    ChurnSchedule churn_;
    uint32_t      churn_tick_ = 0;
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
    const char* display_name() const noexcept override { return "OOP Encapsulated (AoS)"; }

    void init(uint32_t num_sensors) override {
        use_table_ = false;
        init_sensors(num_sensors);
    }

    void init_with_table(const SignalTable& table) override {
        table_     = table;
        use_table_ = true;
        init_sensors(table.size());
    }

    void process_batch(const std::vector<CanFrame>& frames) override {
        if (use_table_) {
            uint32_t idx = 0;
            float val = 0.0f;
            uint8_t flags = 0;
            for (const auto& frame : frames) {
                if (decode_can_frame_fast(frame, table_, idx, val, flags)) {
                    sensors_[idx].on_sample(val, flags, frame.timestamp_ns);
                }
            }
        } else {
            const auto count = static_cast<uint32_t>(sensors_.size());
            uint32_t idx = 0;
            float val = 0.0f;
            uint8_t flags = 0;
            for (const auto& frame : frames) {
                if (decode_can_frame_legacy_fast(frame, count, idx, val, flags)) {
                    sensors_[idx].on_sample(val, flags, frame.timestamp_ns);
                }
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
        return churn_consume_phase();
    }

    void init_churn_state(uint32_t density_percent, uint64_t seed) override {
        churn_tick_ = 0;
        for (auto& s : sensors_) {
            s.hot.status_flags &= static_cast<uint8_t>(~0x40u);
            s.last_alert_tick = 0;
        }
        churn_.reset(static_cast<uint32_t>(sensors_.size()), density_percent, seed, [&](uint32_t idx) {
            sensors_[idx].hot.status_flags |= 0x40u;
        });
    }

    void churn_toggle_phase(uint32_t churn_percent) override {
        const uint32_t tick = ++churn_tick_;
        churn_.step(
            churn_percent,
            [&](uint32_t off_idx) {
                sensors_[off_idx].hot.status_flags &= static_cast<uint8_t>(~0x40u);
                sensors_[off_idx].last_alert_tick = tick;
            },
            [&](uint32_t on_idx) {
                sensors_[on_idx].hot.status_flags |= 0x40u;
                sensors_[on_idx].last_alert_tick = tick;
            }
        );
    }

    uint64_t churn_consume_phase() const override {
        uint64_t checksum = 0;
        for (const auto& sensor : sensors_) {
            if ((sensor.hot.status_flags & 0x40u) != 0u) {
                checksum += sensor.hot.update_count;
            }
        }
        return checksum;
    }

    std::size_t bytes_per_entity() const noexcept override { return sizeof(SensorObject); }
    std::size_t working_set_bytes() const noexcept override {
        return sensors_.size() * sizeof(SensorObject);
    }
    std::size_t hot_working_set_bytes() const noexcept override {
        return working_set_bytes();
    }

    float get_filtered_value(uint32_t sensor_idx) const override { return sensors_.at(sensor_idx).hot.filtered_value; }
    float get_fused_value(uint32_t sensor_idx) const override { return sensors_.at(sensor_idx).hot.fused_value; }
    uint32_t get_update_count(uint32_t sensor_idx) const override { return sensors_.at(sensor_idx).hot.update_count; }
    uint8_t get_status_flags(uint32_t sensor_idx) const override { return sensors_.at(sensor_idx).hot.status_flags; }

private:
    void init_sensors(uint32_t num_sensors) {
        sensors_.clear();
        sensors_.resize(num_sensors);
        for (uint32_t i = 0; i < num_sensors; ++i) {
            sensors_[i].sensor_id = i;
            init_cold_metadata(sensors_[i].meta, i);
        }
        churn_tick_ = 0;
    }

    std::vector<SensorObject> sensors_;
    SignalTable   table_;
    bool          use_table_  = false;
    ChurnSchedule churn_;
    uint32_t      churn_tick_ = 0;
};

// -----------------------------------------------------------------------------
// Tier 3: Manual Hot/Cold Split C++ (Manual SoA variants)
// -----------------------------------------------------------------------------
enum class ManualSoaAlertMode {
    FlagOnly,
    IndexList,
    Bitset
};

template <ManualSoaAlertMode AlertMode>
class ManualSoaPipeline final : public ISensorPipeline {
public:
    static constexpr uint32_t kInvalidPos = 0xFFFFFFFFu;

    const char* name() const noexcept override {
        if constexpr (AlertMode == ManualSoaAlertMode::FlagOnly)  return "Manual_SoA_HotCold";
        if constexpr (AlertMode == ManualSoaAlertMode::IndexList) return "Manual_SoA_IndexList";
        if constexpr (AlertMode == ManualSoaAlertMode::Bitset)    return "Manual_SoA_Bitset";
    }

    const char* display_name() const noexcept override {
        if constexpr (AlertMode == ManualSoaAlertMode::FlagOnly)  return "Manual SoA hot/cold";
        if constexpr (AlertMode == ManualSoaAlertMode::IndexList) return "Manual SoA (Index List)";
        if constexpr (AlertMode == ManualSoaAlertMode::Bitset)    return "Manual SoA (Bitset)";
    }

    const char* legacy_name() const noexcept override {
        if constexpr (AlertMode == ManualSoaAlertMode::FlagOnly) return "OOP_HotColdSplit";
        return name();
    }

    void init(uint32_t num_sensors) override {
        use_table_ = false;
        init_arrays(num_sensors);
    }

    void init_with_table(const SignalTable& table) override {
        table_     = table;
        use_table_ = true;
        init_arrays(table.size());
    }

    void process_batch(const std::vector<CanFrame>& frames) override {
        if (use_table_) {
            uint32_t idx = 0;
            float val = 0.0f;
            uint8_t flags = 0;
            for (const auto& frame : frames) {
                if (decode_can_frame_fast(frame, table_, idx, val, flags)) {
                    auto& h = hot_[idx];
                    compute_sensor_step(
                        val, flags, frame.timestamp_ns, h.alpha,
                        h.filtered_value, h.peak_value, h.last_ts_ns, h.update_count, h.status_flags
                    );
                }
            }
        } else {
            const auto count = static_cast<uint32_t>(hot_.size());
            uint32_t idx = 0;
            float val = 0.0f;
            uint8_t flags = 0;
            for (const auto& frame : frames) {
                if (decode_can_frame_legacy_fast(frame, count, idx, val, flags)) {
                    auto& h = hot_[idx];
                    compute_sensor_step(
                        val, flags, frame.timestamp_ns, h.alpha,
                        h.filtered_value, h.peak_value, h.last_ts_ns, h.update_count, h.status_flags
                    );
                }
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
                const bool currently_active = (hot_[i].status_flags & 0x40u) != 0u;
                set_alert_state(i, !currently_active, tick_idx);
            }
        }
        return churn_consume_phase();
    }

    void init_churn_state(uint32_t density_percent, uint64_t seed) override {
        churn_tick_ = 0;
        for (auto& h : hot_) {
            h.status_flags &= static_cast<uint8_t>(~0x40u);
        }
        std::fill(alert_ticks_.begin(), alert_ticks_.end(), 0u);
        if constexpr (AlertMode == ManualSoaAlertMode::IndexList) {
            active_indices_.clear();
            active_indices_.reserve(hot_.size());
            std::fill(pos_in_active_.begin(), pos_in_active_.end(), kInvalidPos);
        } else if constexpr (AlertMode == ManualSoaAlertMode::Bitset) {
            std::fill(alert_bits_.begin(), alert_bits_.end(), 0ULL);
        }

        churn_.reset(static_cast<uint32_t>(hot_.size()), density_percent, seed, [&](uint32_t idx) {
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
        if constexpr (AlertMode == ManualSoaAlertMode::FlagOnly) {
            for (const auto& h : hot_) {
                if ((h.status_flags & 0x40u) != 0u) {
                    checksum += h.update_count;
                }
            }
        } else if constexpr (AlertMode == ManualSoaAlertMode::IndexList) {
            for (uint32_t idx : active_indices_) {
                checksum += hot_[idx].update_count;
            }
        } else if constexpr (AlertMode == ManualSoaAlertMode::Bitset) {
            for (std::size_t w = 0; w < alert_bits_.size(); ++w) {
                uint64_t word = alert_bits_[w];
                const uint32_t base = static_cast<uint32_t>(w) * 64u;
                while (word != 0ULL) {
                    const unsigned bit = static_cast<unsigned>(std::countr_zero(word));
                    checksum += hot_[base + bit].update_count;
                    word &= (word - 1ULL);
                }
            }
        }
        return checksum;
    }

    std::size_t bytes_per_entity() const noexcept override {
        std::size_t base = sizeof(HotSensorRecord) + sizeof(ColdMetadata) + sizeof(uint32_t);
        if constexpr (AlertMode == ManualSoaAlertMode::IndexList) {
            base += sizeof(uint32_t) * 2;
        }
        return base;
    }

    std::size_t working_set_bytes() const noexcept override {
        std::size_t total = hot_.size() * sizeof(HotSensorRecord) +
                            cold_.size() * sizeof(ColdMetadata) +
                            alert_ticks_.size() * sizeof(uint32_t);
        if constexpr (AlertMode == ManualSoaAlertMode::IndexList) {
            total += pos_in_active_.size() * sizeof(uint32_t) +
                     active_indices_.capacity() * sizeof(uint32_t);
        } else if constexpr (AlertMode == ManualSoaAlertMode::Bitset) {
            total += alert_bits_.size() * sizeof(uint64_t);
        }
        return total;
    }

    std::size_t hot_working_set_bytes() const noexcept override {
        return hot_.size() * sizeof(HotSensorRecord);
    }

    float get_filtered_value(uint32_t sensor_idx) const override { return hot_.at(sensor_idx).filtered_value; }
    float get_fused_value(uint32_t sensor_idx) const override { return hot_.at(sensor_idx).fused_value; }
    uint32_t get_update_count(uint32_t sensor_idx) const override { return hot_.at(sensor_idx).update_count; }
    uint8_t get_status_flags(uint32_t sensor_idx) const override { return hot_.at(sensor_idx).status_flags; }

private:
    void init_arrays(uint32_t num_sensors) {
        hot_.clear();
        cold_.clear();
        alert_ticks_.clear();
        hot_.resize(num_sensors);
        cold_.resize(num_sensors);
        alert_ticks_.resize(num_sensors, 0);
        for (uint32_t i = 0; i < num_sensors; ++i) {
            init_cold_metadata(cold_[i], i);
        }
        if constexpr (AlertMode == ManualSoaAlertMode::IndexList) {
            active_indices_.clear();
            active_indices_.reserve(num_sensors);
            pos_in_active_.assign(num_sensors, kInvalidPos);
        } else if constexpr (AlertMode == ManualSoaAlertMode::Bitset) {
            alert_bits_.assign((static_cast<std::size_t>(num_sensors) + 63u) / 64u, 0ULL);
        }
        churn_tick_ = 0;
    }

    inline void set_alert_state(uint32_t idx, bool active, uint32_t tick_idx) noexcept {
        if (active) {
            hot_[idx].status_flags |= 0x40u;
        } else {
            hot_[idx].status_flags &= static_cast<uint8_t>(~0x40u);
        }
        alert_ticks_[idx] = tick_idx;

        if constexpr (AlertMode == ManualSoaAlertMode::IndexList) {
            uint32_t& pos = pos_in_active_[idx];
            if (active && pos == kInvalidPos) {
                pos = static_cast<uint32_t>(active_indices_.size());
                active_indices_.push_back(idx);
            } else if (!active && pos != kInvalidPos) {
                const uint32_t last_idx = active_indices_.back();
                active_indices_[pos] = last_idx;
                pos_in_active_[last_idx] = pos;
                active_indices_.pop_back();
                pos = kInvalidPos;
            }
        } else if constexpr (AlertMode == ManualSoaAlertMode::Bitset) {
            const uint64_t mask = 1ULL << (idx & 63u);
            if (active) {
                alert_bits_[idx >> 6u] |= mask;
            } else {
                alert_bits_[idx >> 6u] &= ~mask;
            }
        }
    }

    std::vector<HotSensorRecord> hot_;
    std::vector<ColdMetadata>    cold_;
    std::vector<uint32_t>        alert_ticks_;
    std::vector<uint32_t>        active_indices_;
    std::vector<uint32_t>        pos_in_active_;
    std::vector<uint64_t>        alert_bits_;
    SignalTable                  table_;
    bool                         use_table_  = false;
    ChurnSchedule                churn_;
    uint32_t                     churn_tick_ = 0;
};

} // namespace

std::unique_ptr<ISensorPipeline> make_oop_polymorphic_pipeline() {
    return std::make_unique<OopPolymorphicPipeline>();
}

std::unique_ptr<ISensorPipeline> make_oop_encapsulated_pipeline() {
    return std::make_unique<OopEncapsulatedPipeline>();
}

std::unique_ptr<ISensorPipeline> make_oop_hot_cold_pipeline() {
    return std::make_unique<ManualSoaPipeline<ManualSoaAlertMode::FlagOnly>>();
}

std::unique_ptr<ISensorPipeline> make_manual_soa_index_list_pipeline() {
    return std::make_unique<ManualSoaPipeline<ManualSoaAlertMode::IndexList>>();
}

std::unique_ptr<ISensorPipeline> make_manual_soa_bitset_pipeline() {
    return std::make_unique<ManualSoaPipeline<ManualSoaAlertMode::Bitset>>();
}

} // namespace bench
