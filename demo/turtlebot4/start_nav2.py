# Copyright 2026 Amazon.com, Inc. or its affiliates. All Rights Reserved.
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

"""Start the demo's Nav2, launched without autostart, in order.

Nav2 runs on the loopback simulator's clock, which starts only once the
simulator has the map; navigation nodes started before it see the time jump
from 0 and fail waiting for the robot's transforms. So, one step after another:

1. start the map server;
2. wait for /clock;
3. set the robot's initial pose at the map origin, until the simulator
   publishes the robot's transform (it publishes none before);
4. start navigation.

Exits 0 once navigation is active, 1 if a step fails or times out.
"""

import sys
import time

from geometry_msgs.msg import PoseWithCovarianceStamped
from nav2_msgs.srv import ManageLifecycleNodes
import rclpy
from rclpy.node import Node
from rclpy.time import Time
from rosgraph_msgs.msg import Clock
from std_srvs.srv import Trigger
from tf2_ros import Buffer, TransformListener

STEP_TIMEOUT = 60.0  # s; each step
CALL_RESEND = 10.0   # s between is_active checks while STARTUP is unanswered
POSE_RESEND = 1.0    # s between initial poses while the robot is not placed


class Nav2Starter(Node):

    def __init__(self):
        super().__init__('start_nav2')
        self.clock_seen = False
        self.create_subscription(Clock, '/clock', self.on_clock, 1)
        self.pose_pub = self.create_publisher(PoseWithCovarianceStamped, '/initialpose', 1)
        self.tf_buffer = Buffer()
        self.tf_listener = TransformListener(self.tf_buffer, self)

    def on_clock(self, _msg):
        self.clock_seen = True

    def spin_until(self, done, timeout, what, every=None, action=None):
        """Spin until done() is true.

        Meanwhile call action(); once it returns true, again each `every` seconds.
        """
        deadline = time.monotonic() + timeout
        next_action = time.monotonic()
        while not done():
            now = time.monotonic()
            if now > deadline:
                raise RuntimeError(f'timed out after {timeout:.0f} s {what}')
            if action is not None and now >= next_action and action():
                next_action = now + every
            rclpy.spin_once(self, timeout_sec=0.05)

    def startup(self, lifecycle_manager):
        """Start the lifecycle manager's nodes; return once they are active.

        STARTUP is sent once: sent again after the nodes have started, it fails
        and aborts the manager's bringup. Its reply can be lost when the server
        has not yet discovered this new client (seen with the lifecycle
        managers' services right after start), so meanwhile is_active, which
        changes nothing, is asked every CALL_RESEND seconds.
        """
        manage = self.create_client(ManageLifecycleNodes, f'/{lifecycle_manager}/manage_nodes')
        active = self.create_client(Trigger, f'/{lifecycle_manager}/is_active')
        for client in (manage, active):
            if not client.wait_for_service(timeout_sec=STEP_TIMEOUT):
                raise RuntimeError(f'{lifecycle_manager} has no {client.srv_name} service')
        started = manage.call_async(ManageLifecycleNodes.Request(
            command=ManageLifecycleNodes.Request.STARTUP))
        deadline = time.monotonic() + STEP_TIMEOUT
        next_check = time.monotonic() + CALL_RESEND
        check = None
        while True:
            if started.done():
                if not started.result().success:
                    raise RuntimeError(f'{lifecycle_manager} failed to start its nodes')
                break
            if check is not None and check.done() and check.result().success:
                break
            now = time.monotonic()
            if now > deadline:
                raise RuntimeError(f'timed out after {STEP_TIMEOUT:.0f} s starting '
                                   f'{lifecycle_manager}')
            if now >= next_check:
                check = active.call_async(Trigger.Request())
                next_check = now + CALL_RESEND
            rclpy.spin_once(self, timeout_sec=0.05)
        self.get_logger().info(f'{lifecycle_manager}: nodes active')

    def publish_initial_pose(self):
        """Publish the pose once the simulator subscribes; return whether published."""
        if self.pose_pub.get_subscription_count() == 0:
            return False
        pose = PoseWithCovarianceStamped()
        pose.header.frame_id = 'map'
        pose.pose.pose.orientation.w = 1.0
        self.pose_pub.publish(pose)
        return True

    def robot_placed(self):
        return self.tf_buffer.can_transform('map', 'base_footprint', Time())

    def run(self):
        self.startup('lifecycle_manager_map_server')
        self.spin_until(lambda: self.clock_seen, STEP_TIMEOUT, 'waiting for /clock')
        self.spin_until(self.robot_placed, STEP_TIMEOUT, 'waiting for the robot to be placed',
                        every=POSE_RESEND, action=self.publish_initial_pose)
        self.get_logger().info('robot placed at the map origin')
        self.startup('lifecycle_manager_navigation')


def main():
    rclpy.init()
    node = Nav2Starter()
    try:
        node.run()
        return 0
    except RuntimeError as error:
        node.get_logger().error(str(error))
        return 1
    finally:
        node.destroy_node()
        rclpy.try_shutdown()


if __name__ == '__main__':
    sys.exit(main())
