#!/usr/bin/env python3
"""Records one scenario run in memory and prints rates, samples and speed tracking."""
import bisect
import math

import rclpy
from nav_msgs.msg import Odometry
from rclpy.node import Node
from rclpy.qos import QoSProfile
from sensor_msgs.msg import Imu, JointState

import drive_profile as profile

WHEEL_RADIUS = 0.32
TOPICS = {
    "imu": ("/model/ego/imu", Imu),
    "joint": ("/model/ego/joint_state", JointState),
    "ego": ("/model/ego/odometry", Odometry),
    "lead": ("/model/lead/odometry", Odometry),
}


class Check(Node):
    def __init__(self):
        super().__init__("check_run")
        self.data = {k: [] for k in TOPICS}
        for key, (topic, kind) in TOPICS.items():
            self.create_subscription(kind, topic, lambda m, k=key: self.store(k, m), QoSProfile(depth=1000))

    def store(self, key, msg):
        t = msg.header.stamp.sec + msg.header.stamp.nanosec * 1e-9 - profile.LEAD_IN_S
        self.data[key].append((t, msg))

    def done(self):
        return all(d and d[-1][0] >= profile.DURATION_S for d in self.data.values())

    def at(self, key, t):
        rows = self.data[key]
        i = bisect.bisect_right(rows, t + 1e-6, key=lambda r: r[0]) - 1
        return rows[max(i, 0)][1]


def main():
    rclpy.init()
    node = Check()
    while rclpy.ok() and not node.done():
        rclpy.spin_once(node, timeout_sec=0.5)

    print("rates from message stamps, 0-60 s:")
    for key, (topic, _) in TOPICS.items():
        ts = [t for t, _ in node.data[key] if 0 <= t <= profile.DURATION_S]
        gaps = [b - a for a, b in zip(ts, ts[1:])]
        print(f"  {topic:26s} {len(gaps) / (ts[-1] - ts[0]):7.2f} Hz, longest gap {max(gaps) * 1000:.0f} ms")

    print("\n  t s | target km/h | odom km/h | wheel_rl km/h | yaw deg/s (target) | IMU accel x, z | dv/dt | ego x m | ego y m | lead gap m")
    for t in (1, 7, 14.25, 19, 25, 31.25, 37, 45, 53, 59):
        ego, lead, imu, js = (node.at(k, t) for k in ("ego", "lead", "imu", "joint"))
        p, q = ego.pose.pose.position, lead.pose.pose.position
        dv = (node.at("ego", t + 0.05).twist.twist.linear.x - node.at("ego", t - 0.05).twist.twist.linear.x) / 0.1
        wheel = js.velocity[js.name.index("rear_left_wheel_joint")] * WHEEL_RADIUS
        print(f"{t:5.2f} | {profile.ego_speed(t) * 3.6:11.2f} | {ego.twist.twist.linear.x * 3.6:9.2f} | {wheel * 3.6:13.2f} | "
              f"{math.degrees(imu.angular_velocity.z):7.2f} ({math.degrees(profile.ego_yaw_rate(t)):6.2f})   | "
              f"{imu.linear_acceleration.x:6.2f}, {imu.linear_acceleration.z:5.2f} | {dv:5.2f} | {p.x:7.1f} | {p.y:7.2f} | {q.x - p.x:6.1f}")

    rows = [(t, m) for t, m in node.data["ego"] if 0 <= t <= profile.DURATION_S]
    err = max((abs(m.twist.twist.linear.x - profile.ego_speed(t)) * 3.6, t) for t, m in rows)
    pos = [(t, m.pose.pose.position) for t, m in rows]
    dist = sum(math.dist((a.x, a.y), (b.x, b.y)) for (_, a), (_, b) in zip(pos, pos[1:]))
    gap = min(node.at("lead", t).pose.pose.position.x - p.x for t, p in pos)
    print(f"\nlargest speed error {err[0]:.2f} km/h at t={err[1]:.2f} s; distance {dist:.1f} m; "
          f"smallest lead gap {gap:.1f} m (centre to centre)")
    for x, y in profile.OBSTACLES:
        passed = next(((t, p) for t, p in pos if p.x >= x), None)
        print(f"obstacle x={x:.0f}: " + (f"passed at t={passed[0]:.2f} s, {abs(y - passed[1].y):.1f} m to the side" if passed else "NOT PASSED"))
    node.destroy_node()
    rclpy.shutdown()


if __name__ == "__main__":
    main()
