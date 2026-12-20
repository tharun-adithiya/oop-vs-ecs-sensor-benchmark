#pragma once

#include <algorithm>
#include <cstdint>
#include <numeric>
#include <vector>

namespace bench {

/**
 * @brief Deterministic balanced-window churn schedule that decouples
 *        steady-state alert density from per-tick churn rate.
 *
 * Maintains the invariant that exactly active_count_ channels are alerted
 * at every tick across all pipeline implementations.
 */
class ChurnSchedule {
public:
    template <typename InitAlertFn>
    void reset(uint32_t num_sensors, uint32_t density_percent, uint64_t seed, InitAlertFn&& on_init_alert) {
        n_ = num_sensors;
        perm_.resize(num_sensors);
        std::iota(perm_.begin(), perm_.end(), 0u);

        uint64_t rng = seed ^ 0x9E3779B97F4A7C15ULL;
        for (uint32_t i = num_sensors; i > 1; --i) {
            rng += 0x9E3779B97F4A7C15ULL;
            uint64_t z = rng;
            z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
            z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
            z ^= (z >> 31);
            const uint32_t j = static_cast<uint32_t>(z % i);
            std::swap(perm_[i - 1], perm_[j]);
        }

        uint32_t m = static_cast<uint32_t>((static_cast<uint64_t>(num_sensors) * density_percent) / 100ULL);
        if (density_percent > 0u && num_sensors > 1u && m == 0u) {
            m = 1u;
        }
        if (m > num_sensors) {
            m = num_sensors;
        }
        active_count_ = m;
        cursor_       = 0;

        for (uint32_t j = 0; j < active_count_; ++j) {
            on_init_alert(perm_[j]);
        }
    }

    template <typename DeactivateFn, typename ActivateFn>
    void step(uint32_t churn_percent, DeactivateFn&& on_off, ActivateFn&& on_on) {
        if (n_ == 0 || active_count_ == 0 || active_count_ == n_ || churn_percent == 0) {
            return;
        }
        uint32_t k = static_cast<uint32_t>((static_cast<uint64_t>(active_count_) * churn_percent) / 100ULL);
        if (k == 0u) {
            k = 1u;
        }
        k = std::min({k, active_count_, n_ - active_count_});

        for (uint32_t j = 0; j < k; ++j) {
            const uint32_t off_idx = perm_[(cursor_ + j) % n_];
            const uint32_t on_idx  = perm_[(cursor_ + active_count_ + j) % n_];
            on_off(off_idx);
            on_on(on_idx);
        }
        cursor_ = (cursor_ + k) % n_;
    }

    uint32_t active_count() const noexcept { return active_count_; }
    std::size_t memory_bytes() const noexcept { return perm_.size() * sizeof(uint32_t); }

private:
    uint32_t              n_            = 0;
    uint32_t              active_count_ = 0;
    uint32_t              cursor_       = 0;
    std::vector<uint32_t> perm_;
};

} // namespace bench
