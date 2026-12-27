#include "bench/PmuRoi.hpp"

#include <linux/perf_event.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <cstring>

namespace bench {

namespace {

long sys_perf_event_open(
    struct perf_event_attr* hw_event,
    pid_t pid,
    int cpu,
    int group_fd,
    unsigned long flags
) {
    return syscall(__NR_perf_event_open, hw_event, pid, cpu, group_fd, flags);
}

struct EventSpec {
    uint32_t type;
    uint64_t config;
};

constexpr uint64_t hw_cache_cfg(uint64_t id, uint64_t op, uint64_t result) noexcept {
    return id | (op << 8) | (result << 16);
}

// AMD Zen 3 exact PMU configs verified via `perf list --details`:
// - l2_cache_req_stat.ls_rd_blk_c: event=0x64, umask=0x08
// - ls_dmnd_fills_from_sys.mem_io_local: event=0x43, umask=0x08
constexpr EventSpec kGroupA[4] = {
    {PERF_TYPE_HARDWARE, PERF_COUNT_HW_CPU_CYCLES},
    {PERF_TYPE_HARDWARE, PERF_COUNT_HW_INSTRUCTIONS},
    {PERF_TYPE_HW_CACHE, hw_cache_cfg(PERF_COUNT_HW_CACHE_L1D, PERF_COUNT_HW_CACHE_OP_READ, PERF_COUNT_HW_CACHE_RESULT_MISS)},
    {PERF_TYPE_RAW,      0x0864ULL}
};

constexpr EventSpec kGroupB[4] = {
    {PERF_TYPE_RAW,      0x0843ULL},
    {PERF_TYPE_HW_CACHE, hw_cache_cfg(PERF_COUNT_HW_CACHE_DTLB, PERF_COUNT_HW_CACHE_OP_READ, PERF_COUNT_HW_CACHE_RESULT_MISS)},
    {PERF_TYPE_HARDWARE, PERF_COUNT_HW_BRANCH_INSTRUCTIONS},
    {PERF_TYPE_HARDWARE, PERF_COUNT_HW_BRANCH_MISSES}
};

} // namespace

PmuRoiSession::PmuRoiSession(int group_index) {
    const EventSpec* specs = (group_index == 0) ? kGroupA : kGroupB;
    fds_.reserve(4);

    for (int i = 0; i < 4; ++i) {
        struct perf_event_attr pe{};
        pe.type           = specs[i].type;
        pe.size           = sizeof(struct perf_event_attr);
        pe.config         = specs[i].config;
        pe.disabled       = 1;
        pe.exclude_kernel = 1;
        pe.exclude_hv     = 1;
        pe.read_format    = PERF_FORMAT_GROUP;

        const int fd = static_cast<int>(sys_perf_event_open(&pe, 0, -1, group_fd_, 0));
        if (fd < 0) {
            for (int open_fd : fds_) {
                close(open_fd);
            }
            fds_.clear();
            group_fd_ = -1;
            return;
        }
        if (i == 0) {
            group_fd_ = fd;
        }
        fds_.push_back(fd);
    }
}

PmuRoiSession::~PmuRoiSession() {
    for (int fd : fds_) {
        if (fd >= 0) close(fd);
    }
}

void PmuRoiSession::reset() noexcept {
    if (group_fd_ >= 0) {
        ioctl(group_fd_, PERF_EVENT_IOC_RESET, PERF_IOC_FLAG_GROUP);
    }
}

void PmuRoiSession::enable() noexcept {
    if (group_fd_ >= 0) {
        ioctl(group_fd_, PERF_EVENT_IOC_ENABLE, PERF_IOC_FLAG_GROUP);
    }
}

void PmuRoiSession::disable() noexcept {
    if (group_fd_ >= 0) {
        ioctl(group_fd_, PERF_EVENT_IOC_DISABLE, PERF_IOC_FLAG_GROUP);
    }
}

std::vector<uint64_t> PmuRoiSession::read_values() const {
    std::vector<uint64_t> out(4, 0ULL);
    if (group_fd_ < 0) return out;

    struct ReadBuf {
        uint64_t nr;
        uint64_t values[4];
    } buf{};

    const ssize_t n = read(group_fd_, &buf, sizeof(buf));
    if (n >= static_cast<ssize_t>(sizeof(uint64_t) * 5)) {
        for (std::size_t i = 0; i < 4 && i < buf.nr; ++i) {
            out[i] = buf.values[i];
        }
    }
    return out;
}

} // namespace bench
