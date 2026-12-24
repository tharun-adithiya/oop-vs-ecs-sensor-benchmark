#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace bench {

struct PmuRoiCounts {
    bool     supported           = false;
    uint64_t cycles              = 0;
    uint64_t instructions        = 0;
    uint64_t l1d_load_misses     = 0;
    uint64_t l2_demand_dc_misses = 0;
    uint64_t l3_miss_dram_fills  = 0;
    uint64_t dtlb_load_misses    = 0;
    uint64_t branches            = 0;
    uint64_t branch_misses       = 0;

    double ipc() const noexcept {
        return cycles > 0 ? static_cast<double>(instructions) / static_cast<double>(cycles) : 0.0;
    }
    double branch_miss_pct() const noexcept {
        return branches > 0 ? (static_cast<double>(branch_misses) * 100.0) / static_cast<double>(branches) : 0.0;
    }
};

/**
 * @brief Lightweight Linux perf_event_open wrapper for exact Region-of-Interest
 *        (ROI) hardware PMU counting around timed loops only.
 *
 * Uses two 4-event hardware groups (Pass A and Pass B) so Zen 3's 6 GP PMCs
 * never multiplex (100% counting uptime). Excludes kernel and hypervisor space.
 */
class PmuRoiSession {
public:
    explicit PmuRoiSession(int group_index); // 0 = Pass A (4 events), 1 = Pass B (4 events)
    ~PmuRoiSession();

    PmuRoiSession(const PmuRoiSession&) = delete;
    PmuRoiSession& operator=(const PmuRoiSession&) = delete;

    bool valid() const noexcept { return group_fd_ >= 0; }
    void reset() noexcept;
    void enable() noexcept;
    void disable() noexcept;
    std::vector<uint64_t> read_values() const;

private:
    int              group_fd_ = -1;
    std::vector<int> fds_;
};

} // namespace bench
