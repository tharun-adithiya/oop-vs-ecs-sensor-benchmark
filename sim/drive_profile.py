"""Scripted ego and lead motion. Pure functions of scenario time (no ROS, no Gazebo).

Scenario time t = simulation time - LEAD_IN_S. During the lead-in both cars stand still
so that contacts settle and all topics are discovered before the recorded 60 s start.
"""
import math

LEAD_IN_S = 5.0
DURATION_S = 60.0
CMD_PERIOD_MS = 10

LEAD_START_X = 30.0                       # m, ego starts at x = 0
OBSTACLES = ((400.0, -6.0), (700.0, 6.5))  # m, (x, y) of the two static obstacles

# (time s, speed km/h), linear in between
EGO_SPEED = ((0, 0), (2, 0), (12, 60), (20, 60), (26, 90), (38, 90), (43, 40), (50, 40), (54, 50), (60, 0))
LEAD_SPEED = ((0, 0), (1, 0), (11, 60), (20, 65), (27, 85), (38, 85), (44, 45), (50, 45), (54, 55), (60, 5))

# (start s, length s, sideways shift m), done at constant ego speed
LANE_SHIFTS = ((13.0, 5.0, 3.5), (30.0, 5.0, -3.5))


def _interp(points, t):
    if t <= points[0][0]:
        return float(points[0][1])
    for (t0, v0), (t1, v1) in zip(points, points[1:]):
        if t <= t1:
            return v0 + (v1 - v0) * (t - t0) / (t1 - t0)
    return float(points[-1][1])


def ego_speed(t):
    """m/s"""
    return _interp(EGO_SPEED, t) / 3.6


def lead_speed(t):
    """m/s"""
    return _interp(LEAD_SPEED, t) / 3.6


def ego_yaw_rate(t):
    """rad/s. One sine period per lane shift, so the heading returns to zero."""
    for start, length, shift in LANE_SHIFTS:
        if start <= t < start + length:
            amplitude = shift * 2.0 * math.pi / (ego_speed(start) * length * length)
            return amplitude * math.sin(2.0 * math.pi * (t - start) / length)
    return 0.0
