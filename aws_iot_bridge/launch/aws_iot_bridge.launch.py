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

"""
Run the aws_iot_bridge nodes in ONE process sharing ONE AWS IoT connection.

Runs the connection node (owns the connection; publishes the latched
connection status on /aws_iot_bridge/connected) and the selected bridge/utility
nodes in one process (the package's `aws_iot_bridge` executable), all in the
`aws_iot_bridge` namespace:

    /aws_iot_bridge/connection         log tag [aws_iot_bridge.connection]
    /aws_iot_bridge/topics_bridge        log tag [aws_iot_bridge.topics_bridge]
    ...

    ros2 launch aws_iot_bridge aws_iot_bridge.launch.py params_file:=/path/params.yaml \
        allowlists_file:=/path/allowlists.json
    ros2 launch aws_iot_bridge aws_iot_bridge.launch.py params_file:=... \
        enable_actions_bridge:=false enable_rosbag_uploader:=false

The namespace is relative, so including this launch file under a
PushRosNamespace('robot1') gives /robot1/aws_iot_bridge/<node>.

    log_level:=debug   sets the level of every aws_iot_bridge logger (all nodes,
                       the transport, the commands router) — they share the
                       `aws_iot_bridge` logger hierarchy.

    allowlists_file:=  the allowlists file (JSON, a section per node), given
                       to the four bridges and the rosbag uploader as their
                       `allowlists_file` parameter; each reads its section at
                       start.

The params file (per device: the connection settings) is passed to every node,
keyed by node. Use the `/**/aws_iot_bridge/<node>:` form so the same file still
matches when this launch file is nested under a pushed namespace (a plain
`/aws_iot_bridge/...` key would not match /robot1/aws_iot_bridge/...):
  /**/aws_iot_bridge/connection:          iot_endpoint, thing_name (also the
                                          MQTT client ID), certificate_file,
                                          private_key_file, root_ca_file, port,
                                          session_expiry_sec

The nodes are created by the executable itself rather than loaded into a
component container: launch_ros loads components one at a time and waits for
each `load_node` reply with no timeout, so one reply lost to a Fast DDS
service discovery race (ros2/rmw_fastrtps#392) would leave the bridge running
with only the connection node. The nodes are still components
(`ros2 component types aws_iot_bridge`) for anyone who composes them into
their own container.
"""

from launch import LaunchDescription
from launch.actions import DeclareLaunchArgument, OpaqueFunction
from launch.substitutions import LaunchConfiguration
from launch_ros.actions import Node

# Node names (== enable_<name> launch args), in the order the executable creates them.
_NODES = ['topics_bridge', 'parameters_bridge', 'services_bridge', 'actions_bridge',
          'rosbag_uploader', 'diagnostics_reporter']


def _truthy(value):
    return value.strip().lower() in ('1', 'true', 'yes', 'on')


def _bridge(context):
    params_file = LaunchConfiguration('params_file').perform(context)
    allowlists_file = LaunchConfiguration('allowlists_file').perform(context)
    log_level = LaunchConfiguration('log_level').perform(context)
    enabled = [name for name in _NODES
               if _truthy(LaunchConfiguration('enable_' + name).perform(context))]
    if not enabled:
        # The executable runs every node when given none.
        raise RuntimeError('all nodes are disabled; enable at least one')
    parameters = [params_file] if params_file else []
    if allowlists_file:
        parameters.append({'allowlists_file': allowlists_file})
    return [Node(
        package='aws_iot_bridge',
        executable='aws_iot_bridge',
        namespace=LaunchConfiguration('namespace').perform(context),
        parameters=parameters,
        arguments=enabled,
        ros_arguments=['--log-level', 'aws_iot_bridge:=' + log_level] if log_level else [],
        output='screen',
    )]


def generate_launch_description():
    args = [
        DeclareLaunchArgument(
            'params_file', default_value='',
            description='ROS parameters YAML applied to every node'),
        DeclareLaunchArgument(
            'allowlists_file', default_value='',
            description='Allowlists file (JSON) for the four bridges; empty = none'),
        DeclareLaunchArgument(
            'namespace', default_value='aws_iot_bridge',
            description='Namespace for every node (relative: nests under any pushed namespace)'),
        DeclareLaunchArgument(
            'log_level', default_value='',
            description='Level of all aws_iot_bridge loggers (debug, warn, ...); empty: default'),
    ]
    for name in _NODES:
        args.append(DeclareLaunchArgument(
            'enable_' + name, default_value='true',
            description='Run the %s node' % name))
    return LaunchDescription(args + [OpaqueFunction(function=_bridge)])
