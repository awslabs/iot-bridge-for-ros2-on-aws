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

"""The test's own ROS node: observes the graph and the bridge's ROS side."""

import threading
import time

from diagnostic_msgs.msg import DiagnosticArray, DiagnosticStatus, KeyValue
import rclpy
import rclpy.action
from rclpy.executors import MultiThreadedExecutor
from rclpy.parameter import Parameter, parameter_value_to_python
from rclpy.parameter_client import AsyncParameterClient
from rclpy.qos import DurabilityPolicy, QoSProfile, ReliabilityPolicy
from rclpy.signals import SignalHandlerOptions
from std_msgs.msg import Bool, String

CONNECTED_TOPIC = '/aws_iot_bridge/connected'


def _wait_future(future, timeout):
    end = time.monotonic() + timeout
    while not future.done() and time.monotonic() < end:
        # nosemgrep: arbitrary-sleep -- polling interval while waiting for a future
        time.sleep(0.05)
    return future.result() if future.done() else None


class StringListener:
    """Collects std_msgs/String messages on one topic."""

    def __init__(self, node, topic):
        self._node = node
        self._lock = threading.Lock()
        self._received = []
        self._sub = node.create_subscription(String, topic, self._on_msg, 10)

    def _on_msg(self, msg):
        with self._lock:
            self._received.append(msg.data)

    def publisher_count(self):
        return self._sub.get_publisher_count() if self._sub else 0

    def received(self, text):
        with self._lock:
            return any(text in data for data in self._received)

    def close(self):
        self._node.destroy_subscription(self._sub)
        self._sub = None


class RosProbe:

    def __init__(self):
        # No ROS signal handlers: Ctrl-C must reach the runner so teardown runs.
        rclpy.init(signal_handler_options=SignalHandlerOptions.NO)
        self.node = rclpy.create_node('aws_iot_bridge_e2e_test')
        self._executor = MultiThreadedExecutor()
        self._executor.add_node(self.node)
        self._thread = threading.Thread(target=self._executor.spin, daemon=True)
        self._thread.start()

        self._lock = threading.Lock()
        self._connected = []  # every value seen on CONNECTED_TOPIC, in order
        latched = QoSProfile(depth=1, durability=DurabilityPolicy.TRANSIENT_LOCAL,
                             reliability=ReliabilityPolicy.RELIABLE)
        self.node.create_subscription(Bool, CONNECTED_TOPIC, self._on_connected, latched)
        self._diagnostics = self.node.create_publisher(DiagnosticArray, '/diagnostics', 10)
        self._param_clients = {}
        self._service_clients = {}

    def shutdown(self):
        self._executor.shutdown()
        self.node.destroy_node()
        rclpy.try_shutdown()

    # --- graph ---------------------------------------------------------------
    def node_names(self):
        return {(ns.rstrip('/') + '/' + name)
                for name, ns in self.node.get_node_names_and_namespaces()}

    def action_type(self, action):
        """The type of the action server `action` in the graph, or None."""
        # A Node method in Lyrical (which deprecates the rclpy.action function);
        # Jazzy has only the function.
        if hasattr(self.node, 'get_action_names_and_types'):
            actions = self.node.get_action_names_and_types()
        else:
            actions = rclpy.action.get_action_names_and_types(self.node)
        for name, types in actions:
            if name == action and types:
                return types[0]
        return None

    # --- /aws_iot_bridge/connected -------------------------------------------
    def _on_connected(self, msg):
        with self._lock:
            self._connected.append(msg.data)

    def connected(self):
        """Latest connection status, or None if none received yet."""
        with self._lock:
            return self._connected[-1] if self._connected else None

    def connected_mark(self):
        """A position in the status history, for connected_since()."""
        with self._lock:
            return len(self._connected)

    def connected_since(self, mark):
        with self._lock:
            return list(self._connected[mark:])

    # --- topics, parameters, diagnostics ---------------------------------------
    def listen(self, topic):
        return StringListener(self.node, topic)

    def get_parameter(self, node_name, name):
        client = self._param_clients.get(node_name)
        if client is None:
            client = self._param_clients[node_name] = AsyncParameterClient(self.node, node_name)
        if not client.wait_for_services(timeout_sec=5):
            return None
        response = _wait_future(client.get_parameters([name]), 5)
        # A node that does not allow undeclared parameters answers without values.
        return parameter_value_to_python(response.values[0]) if response and response.values \
            else None

    def call_service(self, srv_type, name, timeout_sec=10):
        """Call service `name` of type `srv_type` with an empty request; the
        response, or None. One client per service, kept for later calls."""
        client = self._service_clients.get(name)
        if client is None:
            client = self.node.create_client(srv_type, name)
            if not client.wait_for_service(timeout_sec=timeout_sec):
                self.node.destroy_client(client)
                return None
            # A new client's first request can be lost if sent the moment the
            # service is ready (the server may not have matched the client yet).
            # nosemgrep: arbitrary-sleep -- settle time: a new client's first request can be lost
            time.sleep(1)
            self._service_clients[name] = client
        return _wait_future(client.call_async(srv_type.Request()), timeout_sec)

    def set_parameter(self, node_name, name, value):
        """Set a parameter on another node as `ros2 param set` does; True if it took it."""
        client = self._param_clients.get(node_name)
        if client is None:
            client = self._param_clients[node_name] = AsyncParameterClient(self.node, node_name)
        if not client.wait_for_services(timeout_sec=5):
            return False
        response = _wait_future(client.set_parameters([Parameter(name, value=value)]), 5)
        return bool(response) and all(r.successful for r in response.results)

    def publish_diagnostic(self, name, level, message, values, duration_sec=4.0):
        """Publish one status repeatedly for a few seconds (so discovery can't drop it)."""
        msg = DiagnosticArray()
        msg.status = [DiagnosticStatus(
            level=level, name=name, message=message, hardware_id='e2e-test',
            values=[KeyValue(key=k, value=str(v)) for k, v in values.items()])]
        end = time.monotonic() + duration_sec
        while time.monotonic() < end:
            msg.header.stamp = self.node.get_clock().now().to_msg()
            self._diagnostics.publish(msg)
            # nosemgrep: arbitrary-sleep -- publish period of the staged diagnostics
            time.sleep(0.5)


WARN = DiagnosticStatus.WARN
ERROR = DiagnosticStatus.ERROR
