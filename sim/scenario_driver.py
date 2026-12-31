"""Gazebo Python system: publishes the scripted speed and yaw rate commands.

Loaded by gz-sim-python-system-loader-system, so commands are tied to simulation steps.
"""
from gz.msgs.twist_pb2 import Twist
from gz.transport import Node

import drive_profile as profile


class ScenarioDriver:
    def configure(self, entity, sdf, ecm, event_mgr):
        self.node = Node()
        self.ego = self.node.advertise("/model/ego/cmd_vel", Twist)
        self.lead = self.node.advertise("/model/lead/cmd_vel", Twist)

    def pre_update(self, info, ecm):
        if info.paused:
            return
        ms = round(info.sim_time.total_seconds() * 1000)
        if ms % profile.CMD_PERIOD_MS:
            return
        t = ms / 1000.0 - profile.LEAD_IN_S
        ego = Twist()
        ego.linear.x = profile.ego_speed(t)
        ego.angular.z = profile.ego_yaw_rate(t)
        self.ego.publish(ego)
        lead = Twist()
        lead.linear.x = profile.lead_speed(t)
        self.lead.publish(lead)


def get_system():
    return ScenarioDriver()
