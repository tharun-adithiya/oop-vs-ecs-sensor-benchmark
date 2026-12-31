#include "bench/SignalTable.hpp"

#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <random>
#include <stdexcept>
#include <unordered_set>

namespace bench {

namespace {

uint32_t next_pow2(uint32_t v) noexcept {
    uint32_t p = 1;
    while (p < v) {
        p <<= 1u;
    }
    return p;
}

uint16_t assign_periodic_rate_ms(uint32_t idx) noexcept {
    // 20% @ 100 Hz (10 ms), 30% @ 20 Hz (50 ms), 50% @ 10 Hz (100 ms)
    const uint32_t bucket = idx % 10u;
    if (bucket < 2u) return 10u;
    if (bucket < 5u) return 50u;
    return 100u;
}

} // namespace

void SignalTable::build_index() {
    table_.clear();
    mask_ = 0;
    if (entries_.empty()) {
        return;
    }

    // Load factor <= 0.5 for short probe chains
    const uint32_t cap = std::max<uint32_t>(8u, next_pow2(static_cast<uint32_t>(entries_.size()) * 2u));
    table_.assign(cap, Slot{kEmptyCanId, 0});
    mask_ = cap - 1u;

    for (uint32_t i = 0; i < static_cast<uint32_t>(entries_.size()); ++i) {
        const uint32_t cid = entries_[i].can_id;
        if (cid == kEmptyCanId) {
            throw std::runtime_error("SignalTable: reserved CAN ID 0xFFFFFFFF cannot be used");
        }
        uint32_t pos = hash_can_id(cid) & mask_;
        while (table_[pos].can_id != kEmptyCanId) {
            if (table_[pos].can_id == cid) {
                throw std::runtime_error("SignalTable: duplicate CAN ID in signal table");
            }
            pos = (pos + 1u) & mask_;
        }
        table_[pos] = Slot{cid, i};
    }
}

SignalTable SignalTable::from_yaml(const std::string& yaml_path) {
    YAML::Node root = YAML::LoadFile(yaml_path);
    const YAML::Node signals = root["signals"];
    if (!signals || !signals.IsSequence()) {
        throw std::runtime_error("SignalTable YAML must contain a 'signals' sequence: " + yaml_path);
    }

    SignalTable tbl;
    tbl.entries_.reserve(signals.size());

    std::unordered_set<uint32_t> seen_dense;
    seen_dense.reserve(signals.size());

    uint32_t auto_idx = 0;
    bool contiguous_ids = true;
    uint32_t prev_id = 0;

    for (const auto& node : signals) {
        SignalEntry e{};
        e.can_id    = node["can_id"].as<uint32_t>();
        e.dense_idx = node["dense_idx"] ? node["dense_idx"].as<uint32_t>() : auto_idx;
        e.period_ms = node["period_ms"] ? node["period_ms"].as<uint16_t>() : 10u;
        e.scale     = node["scale"] ? node["scale"].as<float>() : 0.0125f;
        e.offset    = node["offset"] ? node["offset"].as<float>() : -100.0f;

        if (e.period_ms == 0) {
            throw std::runtime_error("SignalTable: period_ms must be > 0");
        }
        if (!seen_dense.insert(e.dense_idx).second) {
            throw std::runtime_error("SignalTable: duplicate dense_idx in YAML");
        }
        if (auto_idx > 0 && e.can_id != prev_id + 1u) {
            contiguous_ids = false;
        }
        prev_id = e.can_id;
        ++auto_idx;
        tbl.entries_.push_back(e);
    }

    for (uint32_t i = 0; i < static_cast<uint32_t>(tbl.entries_.size()); ++i) {
        if (seen_dense.find(i) == seen_dense.end()) {
            throw std::runtime_error("SignalTable: dense_idx values must form a contiguous 0..N-1 range");
        }
    }

    tbl.mode_ = contiguous_ids ? IdMappingMode::Dense : IdMappingMode::Sparse;
    tbl.build_index();
    return tbl;
}

SignalTable SignalTable::replicate(const SignalTable& base, uint32_t copies, bool default_encoding) {
    constexpr uint32_t kMaxExtendedId = 0x1FFFFFFFu;
    if (base.empty() || copies == 0 || copies > (kMaxExtendedId + 1u) / kReplicaIdStride) {
        throw std::runtime_error("SignalTable: cannot replicate (empty table or bad copy count)");
    }
    SignalTable tbl;
    tbl.mode_ = copies == 1 ? base.mode_ : IdMappingMode::Sparse;
    tbl.entries_.reserve(static_cast<std::size_t>(base.size()) * copies);
    for (uint32_t k = 0; k < copies; ++k) {
        for (const SignalEntry& source : base.entries_) {
            if (source.can_id >= kReplicaIdStride) {
                throw std::runtime_error("SignalTable: replicate needs 11-bit base IDs");
            }
            SignalEntry e = source;
            e.can_id    += k * kReplicaIdStride;
            e.dense_idx += k * base.size();
            if (default_encoding) {
                e.scale  = SignalEntry{}.scale;
                e.offset = SignalEntry{}.offset;
            }
            tbl.entries_.push_back(e);
        }
    }
    tbl.build_index();
    return tbl;
}

SignalTable SignalTable::make_synthetic(
    uint32_t num_channels,
    IdMappingMode mode,
    uint64_t seed
) {
    SignalTable tbl;
    tbl.mode_ = mode;
    tbl.entries_.reserve(num_channels);

    if (mode == IdMappingMode::Dense) {
        for (uint32_t i = 0; i < num_channels; ++i) {
            SignalEntry e{};
            e.can_id    = 0x100u + i;
            e.dense_idx = i;
            e.period_ms = assign_periodic_rate_ms(i);
            tbl.entries_.push_back(e);
        }
    } else {
        // Sparse mode: non-contiguous IDs across 11-bit (<= 0x7FF) when small,
        // or 29-bit extended CAN space (<= 0x1FFFFFFF) for larger channel counts.
        const uint32_t max_id = (num_channels <= 1024u) ? 0x7FFu : 0x1FFFFFFFu;
        std::mt19937_64 rng(seed ^ 0x9E3779B97F4A7C15ULL);
        std::uniform_int_distribution<uint32_t> id_dist(0x100u, max_id);

        std::unordered_set<uint32_t> used_ids;
        used_ids.reserve(num_channels);

        for (uint32_t i = 0; i < num_channels; ++i) {
            uint32_t cid = id_dist(rng);
            while (!used_ids.insert(cid).second) {
                cid = id_dist(rng);
            }
            SignalEntry e{};
            e.can_id    = cid;
            e.dense_idx = i;
            e.period_ms = assign_periodic_rate_ms(i);
            tbl.entries_.push_back(e);
        }
    }

    tbl.build_index();
    return tbl;
}

} // namespace bench
