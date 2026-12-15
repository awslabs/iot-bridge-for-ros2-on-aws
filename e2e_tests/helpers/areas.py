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

"""What each test area needs in place BEFORE the bridge starts.

The allowlists file is written before the bridge starts, and the thing has no
shadows. The parameters targets must already be up: the parameters bridge does not
set up a target node that appears after it has read its allowlist.
"""

# --- ROS peers: name -> (command, node it creates) ------------------------------
SLOW_SERVICE_SEC = 4
SLOW_SERVICE_TIMEOUT_SEC = 2  # in the allowlists file: shorter than it takes
LARGE_MESSAGE_BYTES = 40000  # its response is over the 32 KB an execution result may hold

PEERS = {
    'talker': (['ros2', 'run', 'demo_nodes_cpp', 'talker'], '/talker'),
    'fibonacci': (['ros2', 'run', 'action_tutorials_cpp', 'fibonacci_action_server'],
                  '/fibonacci_action_server'),
    'add_two_ints': (['ros2', 'run', 'demo_nodes_cpp', 'add_two_ints_server'],
                     '/add_two_ints_server'),
    # Accepts any parameter; the -p override is declared, with a fixed type.
    'blackboard': (['ros2', 'run', 'demo_nodes_cpp', 'parameter_blackboard',
                    '--ros-args', '-p', 'e2e_double:=0.5'],
                   '/parameter_blackboard'),
    # The same node under another name, mirrored with a `parameters` list.
    'blackboard_subset': (['ros2', 'run', 'demo_nodes_cpp', 'parameter_blackboard',
                           '--ros-args', '-r', '__node:=parameter_blackboard_subset'],
                          '/parameter_blackboard_subset'),
    # Answers success = data, so a request with data false is a service-reported failure.
    'set_bool': (['python3', '-c', '\n'.join([
        'import rclpy',
        'from rclpy.node import Node',
        'from std_srvs.srv import SetBool',
        'def answer(request, response):',
        '    response.success = request.data',
        "    response.message = 'on' if request.data else 'refused'",
        '    return response',
        'rclpy.init()',
        "node = Node('e2e_set_bool')",
        "node.create_service(SetBool, '/e2e_set_bool', answer)",
        'rclpy.spin(node)'])], '/e2e_set_bool'),
    # /e2e_test/fast and /e2e_test/unthrottled at 10 Hz, /e2e_test/refused at 1 Hz.
    'publishers': (['python3', '-c', '\n'.join([
        'import rclpy',
        'from rclpy.node import Node',
        'from std_msgs.msg import String',
        'rclpy.init()',
        "node = Node('e2e_publishers')",
        "fast = node.create_publisher(String, '/e2e_test/fast', 10)",
        "unthrottled = node.create_publisher(String, '/e2e_test/unthrottled', 10)",
        "refused = node.create_publisher(String, '/e2e_test/refused', 10)",
        'count = [0]',
        'def tick():',
        '    count[0] += 1',
        "    fast.publish(String(data=f'fast {count[0]}'))",
        "    unthrottled.publish(String(data=f'unthrottled {count[0]}'))",
        '    if count[0] % 10 == 0:',
        "        refused.publish(String(data=f'refused {count[0]}'))",
        'node.create_timer(0.1, tick)',
        'rclpy.spin(node)'])], '/e2e_publishers'),
    # std_srvs/Trigger services: /e2e_slow answers after SLOW_SERVICE_SEC,
    # /e2e_large with a message of LARGE_MESSAGE_BYTES.
    'triggers': (['python3', '-c', '\n'.join([
        'import time',
        'import rclpy',
        'from rclpy.node import Node',
        'from std_srvs.srv import Trigger',
        'def slow(request, response):',
        f'    time.sleep({SLOW_SERVICE_SEC})',
        '    response.success = True',
        "    response.message = 'slow'",
        '    return response',
        'def large(request, response):',
        '    response.success = True',
        f"    response.message = 'x' * {LARGE_MESSAGE_BYTES}",
        '    return response',
        'rclpy.init()',
        "node = Node('e2e_triggers')",
        "node.create_service(Trigger, '/e2e_slow', slow)",
        "node.create_service(Trigger, '/e2e_large', large)",
        'rclpy.spin(node)'])], '/e2e_triggers'),
}


def recorder_peer(output_dir):
    """Snapshot mode: a rolling in-memory buffer, written only on ~/snapshot."""
    return (['ros2', 'bag', 'record', '--snapshot-mode', '--max-cache-size', '50000000',
             '-s', 'mcap', '-o', str(output_dir), '--topics', '/chatter'], '/rosbag2_recorder')


# --- topics -------------------------------------------------------------------------
TO_CLOUD_IOT_TOPIC = 'telemetry/{thing}/e2e/chatter'
TO_ROBOT_IOT_TOPIC = 'cmd/{thing}/e2e/to_robot'
TO_ROBOT_ROS_TOPIC = '/e2e_test/from_cloud'
FAST_ROS_TOPIC = '/e2e_test/fast'  # 10 Hz
FAST_IOT_TOPIC = 'telemetry/{thing}/e2e/fast'
FAST_THROTTLE_HZ = 2.0
UNTHROTTLED_ROS_TOPIC = '/e2e_test/unthrottled'  # 10 Hz
UNTHROTTLED_IOT_TOPIC = 'telemetry/{thing}/e2e/unthrottled'
QOS0_ROS_TOPIC = '/e2e_test/qos0'
QOS0_IOT_TOPIC = 'cmd/{thing}/e2e/qos0'
FILTERED_ROS_TOPIC = '/e2e_test/filtered'
FILTERED_IOT_TOPIC_FILTER = 'cmd/{thing}/e2e/filtered/+'
# Own to-ROS rows of test_8 and test_8b, which disconnect the bridge.
AFTER_RECONNECT_ROS_TOPIC = '/e2e_test/after_reconnect'
AFTER_RECONNECT_IOT_TOPIC = 'cmd/{thing}/e2e/after_reconnect'
AFTER_RESUME_ROS_TOPIC = '/e2e_test/after_resume'
AFTER_RESUME_IOT_TOPIC = 'cmd/{thing}/e2e/after_resume'
# Outside the e2e policy, which allows only telemetry/<thing>/e2e/* and cmd/<thing>/e2e/*.
REFUSED_FROM_ROS_TOPIC = '/e2e_test/refused'  # 1 Hz
REFUSED_TO_CLOUD_IOT_TOPIC = 'telemetry/{thing}/not_e2e/chatter'
REFUSED_TO_ROBOT_IOT_TOPIC = 'cmd/{thing}/not_e2e/to_robot'
REFUSED_TO_ROBOT_ROS_TOPIC = '/e2e_test/refused_from_cloud'

# No two rows' IoT topics overlap: the bridge would skip the later row.
TOPICS_FILE = {'allowlist': [
    {'from_ros_topic': '/chatter', 'iot_topic': TO_CLOUD_IOT_TOPIC, 'throttle_hz': 2.0},
    {'to_ros_topic': TO_ROBOT_ROS_TOPIC, 'iot_topic_filter': TO_ROBOT_IOT_TOPIC},
    {'from_ros_topic': FAST_ROS_TOPIC, 'iot_topic': FAST_IOT_TOPIC,
     'throttle_hz': FAST_THROTTLE_HZ, 'qos': 1},
    {'from_ros_topic': UNTHROTTLED_ROS_TOPIC, 'iot_topic': UNTHROTTLED_IOT_TOPIC,
     'throttle_hz': 0},
    {'to_ros_topic': QOS0_ROS_TOPIC, 'iot_topic_filter': QOS0_IOT_TOPIC, 'qos': 0},
    {'to_ros_topic': FILTERED_ROS_TOPIC, 'iot_topic_filter': FILTERED_IOT_TOPIC_FILTER},
    {'to_ros_topic': AFTER_RECONNECT_ROS_TOPIC, 'iot_topic_filter': AFTER_RECONNECT_IOT_TOPIC},
    {'to_ros_topic': AFTER_RESUME_ROS_TOPIC, 'iot_topic_filter': AFTER_RESUME_IOT_TOPIC},
    # The policy refuses these: a QoS 1 publish (so the connection stays up) and a
    # subscription. The bridge logs a refusal as a warning.
    {'from_ros_topic': REFUSED_FROM_ROS_TOPIC, 'iot_topic': REFUSED_TO_CLOUD_IOT_TOPIC,
     'qos': 1},
    {'to_ros_topic': REFUSED_TO_ROBOT_ROS_TOPIC,
     'iot_topic_filter': REFUSED_TO_ROBOT_IOT_TOPIC},
]}

# --- parameters -----------------------------------------------------------------------
PARAMETERS_TARGET_NODE = '/parameter_blackboard'
PARAMETERS_TARGET_SHADOW = 'parameter_blackboard'
PARAMETERS_DECLARED_DOUBLE = 'e2e_double'  # declared on the blackboard as a double
PARAMETERS_SUBSET_NODE = '/parameter_blackboard_subset'
PARAMETERS_SUBSET_SHADOW = 'parameter_blackboard_subset'
PARAMETERS_SUBSET = ['e2e_subset_in', 'e2e_local_in']  # the parameters it mirrors
PARAMETERS_CONFIG = {'allowlist': [
    {'ros_node': PARAMETERS_TARGET_NODE},
    {'ros_node': PARAMETERS_SUBSET_NODE, 'parameters': PARAMETERS_SUBSET}]}

# --- services -------------------------------------------------------------------------
SERVICES_CONFIG = {'allowlist': [
    {'ros_service': '/add_two_ints', 'ros_type': 'example_interfaces/srv/AddTwoInts',
     'timeout_sec': 10},
    # Allowlisted, but no node provides the service.
    {'ros_service': '/e2e_no_such_service', 'ros_type': 'example_interfaces/srv/AddTwoInts',
     'timeout_sec': 3},
    {'ros_service': '/e2e_set_bool', 'ros_type': 'std_srvs/srv/SetBool', 'timeout_sec': 10},
    {'ros_service': '/e2e_slow', 'ros_type': 'std_srvs/srv/Trigger',
     'timeout_sec': SLOW_SERVICE_TIMEOUT_SEC},
    {'ros_service': '/e2e_large', 'ros_type': 'std_srvs/srv/Trigger'},
    # The recorder's lifecycle services.
    {'ros_service': '/rosbag2_recorder/pause', 'ros_type': 'rosbag2_interfaces/srv/Pause'},
    {'ros_service': '/rosbag2_recorder/resume', 'ros_type': 'rosbag2_interfaces/srv/Resume'},
    {'ros_service': '/rosbag2_recorder/snapshot',
     'ros_type': 'rosbag2_interfaces/srv/Snapshot'}]}


# --- actions --------------------------------------------------------------------------
FIBONACCI_ACTION = '/fibonacci'


def actions_config(fibonacci_type):
    """The fibonacci peer's type differs between distributions: Jazzy's server
    uses action_tutorials_interfaces/action/Fibonacci, Lyrical's (that package
    is gone) example_interfaces/action/Fibonacci. Both results have `sequence`."""
    return {'allowlist': [{'ros_action': FIBONACCI_ACTION, 'ros_type': fibonacci_type}]}


# --- diagnostics ----------------------------------------------------------------------
DIAGNOSTICS_SHADOW = 'aws_iot_bridge_diagnostics'

# --- the bridge -------------------------------------------------------------------------
BRIDGE_NODES = [
    '/aws_iot_bridge/connection', '/aws_iot_bridge/topics_bridge',
    '/aws_iot_bridge/parameters_bridge', '/aws_iot_bridge/services_bridge',
    '/aws_iot_bridge/actions_bridge', '/aws_iot_bridge/rosbag_uploader',
    '/aws_iot_bridge/diagnostics_reporter',
]


def allowlists(fibonacci_type, bag_dir):
    """This run's fleet allowlists file (the bridge reads it at start).

    `fibonacci_type`: the ROS type of the running fibonacci peer's action;
    `bag_dir`: the uploader's one bag directory."""
    return {
        'topics': TOPICS_FILE,
        'parameters': PARAMETERS_CONFIG,
        'services': SERVICES_CONFIG,
        'actions': actions_config(fibonacci_type),
        'rosbag_uploader': {'bag_directories': [str(bag_dir)]},
    }


def prepare_cloud(aws):
    """A clean thing: no shadows, no pending jobs."""
    aws.reset_thing()
