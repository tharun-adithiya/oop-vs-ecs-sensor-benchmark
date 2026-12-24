#include "bench/SyntheticSource.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <numeric>

namespace bench {

namespace {

inline uint64_t splitmix64(uint64_t& state) noexcept {
    uint64_t z = (state += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
}

inline uint16_t encode_physical_u16(float physical_val) noexcept {
    float raw = (physical_val + 100.0f) / 0.0125f;
    if (raw < 0.0f) raw = 0.0f;
    if (raw > 65535.0f) raw = 65535.0f;
    return static_cast<uint16_t>(raw + 0.5f);
}

constexpr uint32_t kSuperframeTicks = 10u;

inline uint32_t weight_for_period(uint16_t period_ms) noexcept {
    if (period_ms == 0) return 1u;
    const uint32_t w = 100u / static_cast<uint32_t>(period_ms);
    return std::clamp(w, 1u, kSuperframeTicks);
}

} // namespace

void build_priming_batch(
    const SignalTable& table,
    std::vector<CanFrame>& out,
    uint64_t timestamp_ns,
    uint64_t seed
) {
    const auto& entries = table.entries();
    out.clear();
    out.reserve(entries.size());

    uint64_t rng = seed ^ 0xA5A5A5A5A5A5A5A5ULL;
    for (uint32_t i = 0; i < static_cast<uint32_t>(entries.size()); ++i) {
        CanFrame f{};
        f.timestamp_ns = timestamp_ns;
        f.can_id       = entries[i].can_id;
        f.dlc          = 8;

        const uint64_t r = splitmix64(rng);
        // Spread initial values across low (<50), mid (50..450), and high (>450) regimes
        uint16_t raw_u16 = 0;
        const uint32_t band = static_cast<uint32_t>(r % 4u);
        if (band == 0u) {
            raw_u16 = static_cast<uint16_t>(4000u + (r >> 8) % 7000u);   // [-50, 37.5] (< 50)
        } else if (band == 3u) {
            raw_u16 = static_cast<uint16_t>(45000u + (r >> 8) % 15000u); // [462.5, 650] (> 450)
        } else {
            raw_u16 = static_cast<uint16_t>(14000u + (r >> 8) % 28000u); // [75, 425] (mid)
        }
        std::memcpy(&f.data[0], &raw_u16, sizeof(uint16_t));
        f.data[2] = static_cast<uint8_t>((r >> 24) & 0x03u);
        out.push_back(f);
    }
}

SyntheticSource::SyntheticSource(
    const SignalTable& table,
    bool legacy_uniform,
    uint64_t seed,
    uint64_t tick_dt_ns
)
    : table_(&table),
      legacy_uniform_(legacy_uniform),
      seed_(seed),
      tick_dt_ns_(tick_dt_ns),
      rng_state_(seed ^ 0x517cc1b727220a95ULL) {
    if (legacy_uniform_ || table_->empty()) {
        return;
    }

    const auto& entries = table_->entries();
    const uint32_t n = static_cast<uint32_t>(entries.size());

    // Build a 10-tick (100 ms) superframe rate-weighted schedule:
    // 10 ms (100 Hz) -> weight 10 (every tick)
    // 50 ms (20 Hz)  -> weight 2  (phase and phase+5)
    // 100 ms (10 Hz) -> weight 1  (phase)
    // General period_ms -> weight = clamp(100 / period_ms, 1, 10)
    std::array<uint32_t, kSuperframeTicks> bucket_counts{};

    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t w = weight_for_period(entries[i].period_ms);
        const uint32_t phase = static_cast<uint32_t>((static_cast<uint64_t>(i) * 2654435761ULL) % kSuperframeTicks);
        const uint32_t step = kSuperframeTicks / w;
        for (uint32_t k = 0; k < w; ++k) {
            const uint32_t b = (phase + k * step) % kSuperframeTicks;
            ++bucket_counts[b];
        }
    }

    std::array<uint32_t, kSuperframeTicks> bucket_offsets{};
    uint32_t total_slots = 0;
    for (uint32_t b = 0; b < kSuperframeTicks; ++b) {
        bucket_offsets[b] = total_slots;
        total_slots += bucket_counts[b];
    }

    schedule_.resize(total_slots);
    std::array<uint32_t, kSuperframeTicks> write_pos = bucket_offsets;

    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t w = weight_for_period(entries[i].period_ms);
        const uint32_t phase = static_cast<uint32_t>((static_cast<uint64_t>(i) * 2654435761ULL) % kSuperframeTicks);
        const uint32_t step = kSuperframeTicks / w;
        for (uint32_t k = 0; k < w; ++k) {
            const uint32_t b = (phase + k * step) % kSuperframeTicks;
            schedule_[write_pos[b]++] = i;
        }
    }

    // Deterministically shuffle within each 10 ms bucket so CAN arbitration order
    // is mixed across ECUs rather than sorted by dense_idx.
    uint64_t shuf_rng = seed_ ^ 0xD6E8FEB86659FD93ULL;
    for (uint32_t b = 0; b < kSuperframeTicks; ++b) {
        const uint32_t begin = bucket_offsets[b];
        const uint32_t end   = begin + bucket_counts[b];
        for (uint32_t j = end; j > begin + 1; --j) {
            const uint32_t idx = begin + static_cast<uint32_t>(splitmix64(shuf_rng) % (j - begin));
            std::swap(schedule_[j - 1], schedule_[idx]);
        }
    }
}

void SyntheticSource::reset() {
    current_ns_ = 1'000'000'000ULL;
    tick_idx_   = 0;
    cursor_     = 0;
    rng_state_  = seed_ ^ 0x517cc1b727220a95ULL;
}

std::size_t SyntheticSource::next_batch(std::vector<CanFrame>& out, uint32_t max_frames) {
    out.clear();
    if (table_->empty() || max_frames == 0) {
        return 0;
    }

    const auto& entries = table_->entries();
    const uint32_t n = static_cast<uint32_t>(entries.size());
    const uint64_t tick_start_ns = current_ns_;
    const uint64_t dt_step = tick_dt_ns_ / static_cast<uint64_t>(max_frames > 0 ? max_frames : 1u);

    for (uint32_t i = 0; i < max_frames; ++i) {
        uint32_t entry_idx = 0;
        const uint64_t r = splitmix64(rng_state_);

        if (legacy_uniform_) {
            entry_idx = static_cast<uint32_t>(r % n);
        } else {
            entry_idx = schedule_[cursor_];
            ++cursor_;
            if (cursor_ >= schedule_.size()) {
                cursor_ = 0;
            }
        }

        CanFrame f{};
        f.timestamp_ns = tick_start_ns + static_cast<uint64_t>(i) * dt_step;
        f.can_id       = entries[entry_idx].can_id;
        f.dlc          = 8;

        uint16_t raw_u16 = 0;
        if (legacy_uniform_) {
            raw_u16 = static_cast<uint16_t>(1000u + ((r >> 16) % 59001u));
        } else {
            // Vary signal regime dynamically across ticks & channels so branch
            // predictors cannot memorize static outcomes across consecutive ticks.
            const uint32_t phase_bucket = static_cast<uint32_t>((entry_idx + tick_idx_ * 3u + (r >> 40)) % 8u);
            float physical = 200.0f;
            if (phase_bucket <= 1u) {
                physical = 10.0f + static_cast<float>((r >> 16) % 35u);      // < 50
            } else if (phase_bucket >= 6u) {
                physical = 465.0f + static_cast<float>((r >> 16) % 160u);    // > 450
            } else {
                physical = 80.0f + static_cast<float>((r >> 16) % 330u);     // [80, 410]
            }
            // Inject occasional transient spike for branch-heavy spread > 180
            if (((r >> 32) & 0x0Fu) == 0u) {
                physical += 220.0f;
            }
            raw_u16 = encode_physical_u16(physical);
        }

        std::memcpy(&f.data[0], &raw_u16, sizeof(uint16_t));
        f.data[2] = static_cast<uint8_t>((r >> 8) & 0x03u);
        out.push_back(f);
    }

    current_ns_ += tick_dt_ns_;
    ++tick_idx_;
    return out.size();
}

uint32_t SyntheticSource::natural_frames_per_tick(const SignalTable& table) noexcept {
    if (table.empty()) return 0u;
    double sum_per_tick = 0.0;
    for (const auto& e : table.entries()) {
        const uint16_t p = (e.period_ms > 0) ? e.period_ms : 10u;
        sum_per_tick += 10.0 / static_cast<double>(p);
    }
    const uint32_t f = static_cast<uint32_t>(sum_per_tick + 0.5);
    return f > 0u ? f : 1u;
}

} // namespace bench
