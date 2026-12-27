// Prints struct layouts and derives cache lines per hot-record visit for a
// contiguous scan. SensorObject is private to OopPipelines.cpp, so that file is
// included here to get the real type.
#include "../src/OopPipelines.cpp"

#include <cmath>
#include <cstddef>
#include <cstdio>
#include <numeric>
#include <set>

namespace {

constexpr std::size_t kLine = 64;

struct LinesPerVisit {
    double touched;   // distinct lines touched per visit
    double fresh;     // new lines per visit (scan average)
};

// Visit i reads [base + i*stride + offset, ... + size). One alignment cycle is
// 64/gcd(stride, 64) elements; the first cycle is warm-up so that the second
// gives the steady-state count of lines not already touched by the scan.
LinesPerVisit simulate(std::size_t base, std::size_t stride, std::size_t offset, std::size_t size) {
    const std::size_t cycle = kLine / std::gcd(stride, kLine);
    std::set<std::size_t> seen;
    std::size_t touched = 0;
    std::size_t fresh = 0;
    for (std::size_t i = 0; i < 2 * cycle; ++i) {
        const std::size_t first = base + i * stride + offset;
        for (std::size_t line = first / kLine; line <= (first + size - 1) / kLine; ++line) {
            const bool is_new = seen.insert(line).second;
            if (i >= cycle) {
                ++touched;
                fresh += is_new ? 1 : 0;
            }
        }
    }
    return {static_cast<double>(touched) / cycle, static_cast<double>(fresh) / cycle};
}

int failures = 0;

// Reports each base alignment and checks the scan average, which must not depend on it.
void report(const char* label, std::size_t stride, std::size_t offset, double expected_fresh) {
    constexpr std::size_t size = sizeof(bench::HotSensorRecord);
    std::printf("\n%s: stride %zu B, hot record at offset %zu, %zu B\n", label, stride, offset, size);
    std::printf("  base mod 64 | distinct lines touched/visit | new lines/visit (scan average)\n");
    double sum_touched = 0.0;
    double sum_fresh = 0.0;
    for (std::size_t base : {0u, 16u, 32u, 48u}) {
        const LinesPerVisit r = simulate(base, stride, offset, size);
        std::printf("  %11zu | %28.3f | %30.3f\n", base, r.touched, r.fresh);
        sum_touched += r.touched;
        sum_fresh += r.fresh;
        if (std::fabs(r.fresh - expected_fresh) > 1e-12) {
            std::printf("  FAIL: expected %.3f new lines/visit\n", expected_fresh);
            ++failures;
        }
    }
    std::printf("  %11s | %28.3f | %30.3f\n", "mean", sum_touched / 4, sum_fresh / 4);
}

#define TYPE_LINE(T) std::printf("%-24s sizeof %3zu  alignof %zu\n", #T, sizeof(bench::T), alignof(bench::T))
#define FIELD_LINE(T, f) std::printf("  offsetof %-22s %3zu\n", #f, offsetof(bench::T, f))

}  // namespace

int main() {
    using bench::HotSensorRecord;
    using bench::SensorObject;

    TYPE_LINE(SensorObject);
    FIELD_LINE(SensorObject, sensor_id);
    FIELD_LINE(SensorObject, last_alert_tick);
    FIELD_LINE(SensorObject, hot);
    FIELD_LINE(SensorObject, meta);
    TYPE_LINE(HotSensorRecord);
    TYPE_LINE(ColdMetadata);

    report("OOP_Encapsulated", sizeof(SensorObject), offsetof(SensorObject, hot), 1.5);
    // Manual SoA and EnTT component pages both store HotSensorRecord back to back.
    report("Manual_SoA_HotCold / ECS", sizeof(HotSensorRecord), 0, 0.5);

    return failures == 0 ? 0 : 1;
}
