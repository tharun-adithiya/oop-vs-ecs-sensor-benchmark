// Records the ego scenario as a candump trace.
//
//   trace_recorder <signals.yaml> <commands.txt> <out.candump> [--no-faults]
//
// --no-faults ignores the 'injected' section of the signal table.
//
// Each signal is sampled at T = phase + n * period (scenario time) from the latest
// message stamped at or before T. A sample is computed only once the clock is past
// T plus one publish period and every stream has delivered a message stamped after T,
// so the order in which messages arrive cannot change the result.
#include "bench/SignalCodec.hpp"

#include <nav_msgs/msg/odometry.hpp>
#include <rclcpp/rclcpp.hpp>
#include <rosgraph_msgs/msg/clock.hpp>
#include <sensor_msgs/msg/imu.hpp>
#include <sensor_msgs/msg/joint_state.hpp>
#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <functional>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

constexpr int64_t kMs = 1'000'000;
constexpr int64_t kPublishPeriod = 10 * kMs;
constexpr int64_t kAccelWindow = 50 * kMs;
constexpr int64_t kBaseUs = 1'000'000'000;  // trace time starts at 1000 s
constexpr double kDeg = 180.0 / M_PI;
constexpr double kKmh = 3.6;
constexpr double kWheelRadius = 0.32;
constexpr double kEngineRatio = 3.5;
constexpr double kCapSeconds = 600.0;

struct Odom {
    double x, y, yaw, vx, vy, path;
};
struct ImuSample {
    double az, wx, wy, wz;
};
struct Joints {
    std::array<double, 4> wheel;  // rad/s: fl, fr, rl, rr
    double steering;              // rad
};

template <typename T>
struct Stream {
    const char* name;
    std::vector<std::pair<int64_t, T>> rows{};  // scenario time in ns

    void add(int64_t t, const T& v) {
        if (!rows.empty() && t <= rows.back().first) {
            throw std::runtime_error(std::string(name) + ": time stamps not increasing");
        }
        rows.emplace_back(t, v);
    }
    bool past(int64_t t) const { return !rows.empty() && rows.back().first > t; }
    const T& at(int64_t t) const {
        auto it = std::upper_bound(rows.begin(), rows.end(), t,
                                   [](int64_t v, const auto& r) { return v < r.first; });
        if (it == rows.begin()) throw std::runtime_error(std::string(name) + ": no message before sample time");
        return std::prev(it)->second;
    }
    // Messages lost between from and to show up as gaps longer than one publish period.
    int gaps(int64_t from, int64_t to) const {
        int n = 0;
        for (std::size_t i = 1; i < rows.size(); ++i) {
            if (rows[i].first > from && rows[i - 1].first < to &&
                rows[i].first - rows[i - 1].first != kPublishPeriod) ++n;
        }
        return n;
    }
};

struct Scenario {
    int64_t lead_in = 0;
    int64_t duration = 0;
    std::array<std::array<double, 2>, 2> obstacles{};
    std::vector<std::array<double, 2>> commands;  // per 10 ms: speed m/s, yaw rate rad/s
};

struct Signal {
    std::string name;
    uint32_t can_id;
    int64_t period, phase;
    double scale, offset;
    std::function<double(int64_t)> value;
};

struct Fault {
    std::string signal, kind;
    int64_t start = 0, end = 0;
    uint16_t raw = 0;
};

struct Frame {
    int64_t t_us;
    uint32_t can_id;
    uint16_t raw;
};

int64_t seconds_to_ns(double s) { return std::llround(s * 1e9); }

class Recorder : public rclcpp::Node {
public:
    Recorder(const std::string& signals, const std::string& commands, std::string out, bool no_faults)
        : Node("trace_recorder"), out_(std::move(out)) {
        load_scenario(commands);
        load_signals(signals);
        if (no_faults) faults_.clear();
        const auto qos = rclcpp::QoS(rclcpp::KeepLast(20000)).reliable();
        clock_sub_ = create_subscription<rosgraph_msgs::msg::Clock>("/clock", qos,
            [this](const rosgraph_msgs::msg::Clock& m) { clock_ = scenario_time(m.clock); advance(); });
        imu_sub_ = create_subscription<sensor_msgs::msg::Imu>("/model/ego/imu", qos,
            [this](const sensor_msgs::msg::Imu& m) {
                imu_.add(scenario_time(m.header.stamp),
                         {m.linear_acceleration.z, m.angular_velocity.x, m.angular_velocity.y, m.angular_velocity.z});
                advance();
            });
        joint_sub_ = create_subscription<sensor_msgs::msg::JointState>("/model/ego/joint_state", qos,
            [this](const sensor_msgs::msg::JointState& m) { on_joints(m); advance(); });
        ego_sub_ = create_subscription<nav_msgs::msg::Odometry>("/model/ego/odometry", qos,
            [this](const nav_msgs::msg::Odometry& m) { on_odom(ego_, m); advance(); });
        lead_sub_ = create_subscription<nav_msgs::msg::Odometry>("/model/lead/odometry", qos,
            [this](const nav_msgs::msg::Odometry& m) { on_odom(lead_, m); advance(); });
        last_progress_ = std::chrono::steady_clock::now();
        watchdog_ = create_wall_timer(std::chrono::seconds(1), [this] {
            if (std::chrono::steady_clock::now() - last_progress_ > std::chrono::seconds(20)) {
                throw std::runtime_error("no progress for 20 s, trace not written");
            }
        });
    }

    bool finished() const { return finished_; }

private:
    int64_t scenario_time(const builtin_interfaces::msg::Time& t) const {
        return int64_t{t.sec} * 1'000'000'000 + t.nanosec - scenario_.lead_in;
    }

    void load_scenario(const std::string& path) {
        std::ifstream in(path);
        double lead_in = 0, duration = 0;
        auto& o = scenario_.obstacles;
        in >> lead_in >> duration >> o[0][0] >> o[0][1] >> o[1][0] >> o[1][1];
        std::array<double, 2> c{};
        while (in >> c[0] >> c[1]) scenario_.commands.push_back(c);
        scenario_.lead_in = seconds_to_ns(lead_in);
        scenario_.duration = seconds_to_ns(duration);
        if (scenario_.duration <= 0 ||
            static_cast<int64_t>(scenario_.commands.size()) * kPublishPeriod < scenario_.duration) {
            throw std::runtime_error("incomplete scenario file: " + path);
        }
    }

    void load_signals(const std::string& path) {
        const auto root = YAML::LoadFile(path);
        const auto values = value_functions();
        for (const auto& n : root["signals"]) {
            const auto name = n["name"].as<std::string>();
            const auto f = values.find(name);
            if (f == values.end()) throw std::runtime_error("unknown signal in YAML: " + name);
            Signal s{name, n["can_id"].as<uint32_t>(), n["period_ms"].as<int64_t>() * kMs,
                     n["phase_ms"].as<int64_t>() * kMs, n["scale"].as<double>(), n["offset"].as<double>(), f->second};
            if (s.period <= 0 || s.phase < 0 || s.phase >= s.period || s.can_id > 0x7FF) {
                throw std::runtime_error("bad period, phase or CAN ID: " + name);
            }
            signals_.push_back(std::move(s));
        }
        std::sort(signals_.begin(), signals_.end(), [](const Signal& a, const Signal& b) { return a.can_id < b.can_id; });
        for (const auto& n : root["injected"]) {
            Fault f;
            f.signal = n["signal"].as<std::string>();
            f.kind = n["kind"].as<std::string>();
            if (f.kind == "dropout") {
                f.start = seconds_to_ns(n["start_s"].as<double>());
                f.end = seconds_to_ns(n["end_s"].as<double>());
            } else if (f.kind == "raw_value") {
                f.start = seconds_to_ns(n["time_s"].as<double>());
                f.raw = n["raw"].as<uint16_t>();
            } else {
                throw std::runtime_error("unknown fault kind: " + f.kind);
            }
            faults_.push_back(f);
        }
    }

    void on_joints(const sensor_msgs::msg::JointState& m) {
        auto index = [&](const std::string& joint) {
            const auto it = std::find(m.name.begin(), m.name.end(), joint);
            if (it == m.name.end()) throw std::runtime_error("joint missing: " + joint);
            return static_cast<std::size_t>(it - m.name.begin());
        };
        Joints j{};
        const char* corners[] = {"front_left", "front_right", "rear_left", "rear_right"};
        for (int i = 0; i < 4; ++i) j.wheel[i] = m.velocity[index(std::string(corners[i]) + "_wheel_joint")];
        j.steering = 0.5 * (m.position[index("front_left_steering_joint")] + m.position[index("front_right_steering_joint")]);
        joints_.add(scenario_time(m.header.stamp), j);
    }

    void on_odom(Stream<Odom>& s, const nav_msgs::msg::Odometry& m) {
        const auto& p = m.pose.pose.position;
        const auto& q = m.pose.pose.orientation;
        const int64_t t = scenario_time(m.header.stamp);
        Odom o{p.x, p.y, std::atan2(2 * (q.w * q.z + q.x * q.y), 1 - 2 * (q.y * q.y + q.z * q.z)),
               m.twist.twist.linear.x, m.twist.twist.linear.y, 0.0};
        if (t > 0 && !s.rows.empty()) {
            const Odom& b = s.rows.back().second;
            o.path = b.path + std::hypot(o.x - b.x, o.y - b.y);
        }
        s.add(t, o);
    }

    double range(int64_t t, double x, double y) const {
        const Odom& e = ego_.at(t);
        return std::hypot(x - e.x, y - e.y);
    }
    double azimuth(int64_t t, double x, double y) const {
        const Odom& e = ego_.at(t);
        return std::remainder(std::atan2(y - e.y, x - e.x) - e.yaw, 2 * M_PI) * kDeg;
    }
    double lead_range(int64_t t) const { return range(t, lead_.at(t).x, lead_.at(t).y); }
    double lead_range_rate(int64_t t) const {
        const Odom &e = ego_.at(t), &l = lead_.at(t);
        const double dx = l.x - e.x, dy = l.y - e.y;
        const double dvx = (l.vx * std::cos(l.yaw) - l.vy * std::sin(l.yaw)) - (e.vx * std::cos(e.yaw) - e.vy * std::sin(e.yaw));
        const double dvy = (l.vx * std::sin(l.yaw) + l.vy * std::cos(l.yaw)) - (e.vx * std::sin(e.yaw) + e.vy * std::cos(e.yaw));
        return (dx * dvx + dy * dvy) / std::hypot(dx, dy);
    }

    std::map<std::string, std::function<double(int64_t)>> value_functions() const {
        using T = int64_t;
        std::map<std::string, std::function<double(T)>> v;
        const char* wheels[] = {"wheel_speed_fl", "wheel_speed_fr", "wheel_speed_rl", "wheel_speed_rr"};
        for (int i = 0; i < 4; ++i) {
            v[wheels[i]] = [this, i](T t) { return joints_.at(t).wheel[i] * kWheelRadius * kKmh; };
        }
        v["accel_x"] = [this](T t) { return (ego_.at(t).vx - ego_.at(t - kAccelWindow).vx) / (kAccelWindow * 1e-9); };
        v["accel_y"] = [this](T t) { return ego_.at(t).vx * imu_.at(t).wz; };
        v["accel_z"] = [this](T t) { return imu_.at(t).az; };
        v["roll_rate"] = [this](T t) { return imu_.at(t).wx * kDeg; };
        v["pitch_rate"] = [this](T t) { return imu_.at(t).wy * kDeg; };
        v["yaw_rate"] = [this](T t) { return imu_.at(t).wz * kDeg; };
        v["steering_angle"] = [this](T t) { return joints_.at(t).steering * kDeg; };
        v["ego_x"] = [this](T t) { return ego_.at(t).x; };
        v["ego_y"] = [this](T t) { return ego_.at(t).y; };
        v["ego_heading"] = [this](T t) { return ego_.at(t).yaw * kDeg; };
        v["ego_vx"] = [this](T t) { return ego_.at(t).vx * kKmh; };
        v["ego_vy"] = [this](T t) { return ego_.at(t).vy * kKmh; };
        v["lead_range"] = [this](T t) { return lead_range(t); };
        v["lead_range_rate"] = [this](T t) { return lead_range_rate(t); };
        v["lead_azimuth"] = [this](T t) { return azimuth(t, lead_.at(t).x, lead_.at(t).y); };
        v["lead_speed"] = [this](T t) { return lead_.at(t).vx * kKmh; };
        for (int i = 0; i < 2; ++i) {
            const std::string obs = "obs" + std::to_string(i + 1);
            const auto [x, y] = scenario_.obstacles[i];
            v[obs + "_range"] = [this, x = x, y = y](T t) { return range(t, x, y); };
            v[obs + "_azimuth"] = [this, x = x, y = y](T t) { return azimuth(t, x, y); };
        }
        v["odometer"] = [this](T t) { return ego_.at(t).path; };
        v["engine_rpm"] = [this](T t) {
            const auto& w = joints_.at(t).wheel;
            return 0.5 * (w[2] + w[3]) * 60.0 / (2 * M_PI) * kEngineRatio;
        };
        v["time_headway"] = [this](T t) {
            const double speed = ego_.at(t).vx;
            return speed < 0.1 ? kCapSeconds : std::min(lead_range(t) / speed, kCapSeconds);
        };
        v["ttc"] = [this](T t) {
            const double closing = -lead_range_rate(t);
            return closing < 0.1 ? kCapSeconds : std::min(lead_range(t) / closing, kCapSeconds);
        };
        v["speed_target"] = [this](T t) { return scenario_.commands.at(t / kPublishPeriod)[0] * kKmh; };
        v["yaw_rate_target"] = [this](T t) { return scenario_.commands.at(t / kPublishPeriod)[1] * kDeg; };
        v["path_curvature"] = [this](T t) {
            const double speed = ego_.at(t).vx;
            return speed < 1.0 ? 0.0 : imu_.at(t).wz / speed * 1000.0;
        };
        v["nearest_object"] = [this](T t) {
            const auto& o = scenario_.obstacles;
            return std::min({lead_range(t), range(t, o[0][0], o[0][1]), range(t, o[1][0], o[1][1])});
        };
        v["coolant_temp"] = [](T t) { return 90.0 - 70.0 * std::exp(-t * 1e-9 / 40.0); };
        v["ambient_temp"] = [](T t) { return 22.0 + 0.5 * std::sin(2 * M_PI * t * 1e-9 / 60.0); };
        v["battery_voltage"] = [](T t) { return 13.8 + 0.1 * std::sin(2 * M_PI * t * 1e-9 / 7.0); };
        v["fuel_level"] = [](T t) { return 60.0 - 0.002 * t * 1e-9; };
        return v;
    }

    void advance() {
        last_progress_ = std::chrono::steady_clock::now();
        while (!finished_ && clock_ >= next_ + kPublishPeriod && imu_.past(next_) && joints_.past(next_) &&
               ego_.past(next_) && lead_.past(next_)) {
            sample(next_);
            next_ += kPublishPeriod;
            if (next_ >= scenario_.duration) finish();
        }
    }

    void sample(int64_t t) {
        for (const Signal& s : signals_) {
            if (t < s.phase || (t - s.phase) % s.period != 0) continue;
            const double value = s.value(t);
            if (!std::isfinite(value)) throw std::runtime_error("not a number: " + s.name);
            bool clamped = false;
            uint16_t raw = bench::encode_raw(value, s.scale, s.offset, &clamped);
            if (clamped) ++clamped_;
            bool drop = false;
            for (const Fault& f : faults_) {
                if (f.signal != s.name) continue;
                if (f.kind == "dropout" && t >= f.start && t < f.end) drop = true;
                if (f.kind == "raw_value" && t == f.start) raw = f.raw;
            }
            if (drop) {
                ++dropped_;
                continue;
            }
            frames_.push_back({kBaseUs + (t + 500) / 1000, s.can_id, raw});
        }
    }

    void finish() {
        const int64_t from = -kAccelWindow, to = scenario_.duration;
        const int gaps = imu_.gaps(from, to) + joints_.gaps(from, to) + ego_.gaps(from, to) + lead_.gaps(from, to);
        if (gaps > 0) throw std::runtime_error(std::to_string(gaps) + " gaps in the input streams, trace not written");

        std::stable_sort(frames_.begin(), frames_.end(), [](const Frame& a, const Frame& b) {
            return a.t_us != b.t_us ? a.t_us < b.t_us : a.can_id < b.can_id;
        });
        std::FILE* f = std::fopen(out_.c_str(), "w");
        if (!f) throw std::runtime_error("cannot write " + out_);
        for (const Frame& r : frames_) {
            char line[64];
            bench::format_candump_line(line, sizeof(line), r.t_us, r.can_id, r.raw);
            std::fputs(line, f);
        }
        if (std::fclose(f) != 0) throw std::runtime_error("error while writing " + out_);
        std::printf("wrote %zu frames to %s, no stream gaps, %d values clamped, %d frames dropped by injection\n",
                    frames_.size(), out_.c_str(), clamped_, dropped_);
        finished_ = true;
    }

    std::string out_;
    Scenario scenario_;
    std::vector<Signal> signals_;
    std::vector<Fault> faults_;
    Stream<ImuSample> imu_{"imu"};
    Stream<Joints> joints_{"joint_state"};
    Stream<Odom> ego_{"ego odometry"};
    Stream<Odom> lead_{"lead odometry"};
    int64_t clock_ = INT64_MIN;
    int64_t next_ = 0;
    std::vector<Frame> frames_;
    int clamped_ = 0;
    int dropped_ = 0;
    bool finished_ = false;
    std::chrono::steady_clock::time_point last_progress_;
    rclcpp::Subscription<rosgraph_msgs::msg::Clock>::SharedPtr clock_sub_;
    rclcpp::Subscription<sensor_msgs::msg::Imu>::SharedPtr imu_sub_;
    rclcpp::Subscription<sensor_msgs::msg::JointState>::SharedPtr joint_sub_;
    rclcpp::Subscription<nav_msgs::msg::Odometry>::SharedPtr ego_sub_, lead_sub_;
    rclcpp::TimerBase::SharedPtr watchdog_;
};

}  // namespace

int main(int argc, char** argv) {
    const auto args = rclcpp::init_and_remove_ros_arguments(argc, argv);
    const bool no_faults = args.size() == 5 && args[4] == "--no-faults";
    if (args.size() != 4 && !no_faults) {
        std::fprintf(stderr, "usage: trace_recorder <signals.yaml> <commands.txt> <out.candump> [--no-faults]\n");
        return 2;
    }
    try {
        auto node = std::make_shared<Recorder>(args[1], args[2], args[3], no_faults);
        rclcpp::executors::SingleThreadedExecutor executor;
        executor.add_node(node);
        while (rclcpp::ok() && !node->finished()) executor.spin_once(std::chrono::milliseconds(500));
        const bool ok = node->finished();
        rclcpp::shutdown();
        return ok ? 0 : 1;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "trace_recorder: %s\n", e.what());
        rclcpp::shutdown();
        return 1;
    }
}
