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

"""Simulated TurtleBot4 with Nav2 for the demo, shown in a 3D RViz view.

Uses Nav2's loopback simulation (no Gazebo, no physics): it integrates /cmd_vel
into the robot's pose and computes a laser scan from the map. Starts:

- Nav2's `tb4_loopback_simulation.launch.py` on the depot map, with a lighter
  simulated laser (see LOOPBACK_PARAMS), a longer navigator timeout (see
  BT_NAVIGATOR_PARAMS) and a charging dock (see DOCK);
- `joint_state_publisher`, so RViz can draw the robot's wheels;
- `map_walls.py`, which draws the map's walls as 3D blocks;
- RViz with `demo_view.rviz`;
- Nav2, started in order once the simulator runs (by `start_nav2.py`),
  with an initial pose at the map origin, which the loopback robot needs
  before it publishes its transforms;
- a rosbag2 recorder in snapshot mode (`/rosbag2_recorder`), which keeps about
  the last minute of RECORDED_TOPICS in memory and writes it to a bag in
  `bag_dir` only when its `~/snapshot` service is called (see recorder_options()).

All of them get `fastdds_profile.xml` as their default Fast DDS profile (see
that file), unless a profiles file is set in the environment already.

Run from the repository root:

    ros2 launch ./demo/turtlebot4/sim_bringup.launch.py [bag_dir:=<new directory>]
"""

import os
from pathlib import Path
# Fixed commands only, run as argument lists and never through a shell.
import subprocess  # nosec B404
import tempfile
import time

from ament_index_python.packages import get_package_share_directory
from launch import LaunchDescription
from launch.actions import (DeclareLaunchArgument, ExecuteProcess, IncludeLaunchDescription,
                            SetEnvironmentVariable)
from launch.launch_description_sources import PythonLaunchDescriptionSource
from launch.substitutions import LaunchConfiguration
from launch_ros.actions import Node
from nav2_common.launch import RewrittenYaml
import yaml

HERE = Path(__file__).resolve().parent

# The loopback simulator ray-casts its laser scan in Python on the thread that
# also moves the robot, so an expensive scan slows the robot down. These cut
# the cost about eightfold; Nav2's collision monitor accepts scans up to 1 s old.
LOOPBACK_PARAMS = {
    'loopback_simulator.ros__parameters.scan_range_max': '6.0',          # m (30 in Nav2's file)
    'loopback_simulator.ros__parameters.scan_angle_increment': '0.05234',  # 120 rays (240)
    'loopback_simulator.ros__parameters.scan_publish_dur': '0.2',        # 5 Hz (10 Hz)
}

# The navigator gives each new goal of its action clients (follow_path, about
# once a second while it replans) default_server_timeout to be acknowledged,
# else it aborts the navigation. Nav2's 20 ms was missed once in a patrol here
# (a missed waypoint in the Job's result).
BT_NAVIGATOR_PARAMS = {
    'bt_navigator.ros__parameters.default_server_timeout': '100',        # ms (20)
}

# A charging dock for Nav2's docking server, which Nav2's file configures with
# a dock type but no dock: `home_dock`, 2 m east of the start, facing east (the
# robot drives onto it from 0.7 m in front). The simulation has no dock to
# detect, so the dock's pose is taken as given (no external detection), and it
# reports no battery, so "charging" means "on the dock".
DOCK = {
    'docks': ['home_dock'],
    'home_dock': {'type': 'simple_charging_dock', 'frame': 'map', 'pose': [2.0, 0.0, 0.0]},
}
DOCK_TYPE_PARAMS = {'use_external_detection_pose': False}

RECORDED_TOPICS = ['/odom', '/scan', '/plan', '/tf', '/cmd_vel']
RECORDER_SECONDS = 60
# Without --max-cache-duration (Jazzy) the buffer is bounded in bytes only.
# RECORDED_TOPICS come to about 53 KB/s while the robot drives (measured in
# this simulation), so 4 MB is about 75 s of driving, and more while it stands
# still.
RECORDER_CACHE_BYTES = 4_000_000


def recorder_options():
    """Return the `ros2 bag record` options after `--snapshot-mode`.

    Uses what this rosbag2 offers (its `--help` says; rosbag2 0.33.1, in
    Lyrical, added both options):

    - `--max-cache-duration`: keep exactly the last RECORDER_SECONDS; else
      RECORDER_CACHE_BYTES.
    - `--repeat-transient-local`: write the latest /tf_static into every
      snapshot. /tf_static is published once, at startup, so a rolling buffer
      soon drops it; without this option it is not recorded at all.
    """
    try:
        help_text = subprocess.run(  # nosec B603 B607
            ['ros2', 'bag', 'record', '--help'],
            capture_output=True, text=True, timeout=60).stdout
    except (OSError, subprocess.SubprocessError):
        help_text = ''
    if '--max-cache-duration' in help_text:
        options = ['--max-cache-size', '0', '--max-cache-duration', str(RECORDER_SECONDS)]
    else:
        options = ['--max-cache-size', str(RECORDER_CACHE_BYTES)]
    topics = list(RECORDED_TOPICS)
    if '--repeat-transient-local' in help_text:
        options += ['--repeat-transient-local', '/tf_static']
        topics.append('/tf_static')
    return options + ['--topics', *topics]


def default_bag_dir():
    """Return a new directory for this run's bags (rosbag2 refuses an existing one)."""
    return os.path.join(
        tempfile.gettempdir(), 'ros2-bridge-demo', 'bags', time.strftime('%Y%m%d-%H%M%S'))


def rviz_env():
    """Return extra environment for RViz: under WSL, render on the GPU.

    WSL's Mesa defaults to software rendering; its d3d12 driver uses the
    Windows GPU. Elsewhere Mesa already picks the right driver.
    """
    if os.path.exists('/dev/dxg') and 'GALLIUM_DRIVER' not in os.environ:
        return {'GALLIUM_DRIVER': 'd3d12'}
    return {}


def nav2_params_with_dock(nav2_bringup):
    """Return a copy of Nav2's params file with DOCK added (in a new temporary file).

    RewrittenYaml cannot write lists, so the dock is added to the YAML itself.
    """
    with open(os.path.join(nav2_bringup, 'params', 'nav2_params.yaml'), encoding='utf-8') as f:
        params = yaml.safe_load(f)
    docking = params['docking_server']['ros__parameters']
    docking.update(DOCK)
    docking['simple_charging_dock'].update(DOCK_TYPE_PARAMS)
    fd, path = tempfile.mkstemp(prefix='nav2_params_', suffix='.yaml')
    with os.fdopen(fd, 'w') as f:
        yaml.safe_dump(params, f, sort_keys=False)
    return path


def fastdds_profile():
    """Return actions that make fastdds_profile.xml the default Fast DDS profile.

    Fast DDS 2 (Jazzy) and 3 (Lyrical) read the file from differently named
    variables. Nothing is set if either is set already.
    """
    names = ['FASTRTPS_DEFAULT_PROFILES_FILE', 'FASTDDS_DEFAULT_PROFILES_FILE']
    if any(name in os.environ for name in names):
        return []
    return [SetEnvironmentVariable(name, str(HERE / 'fastdds_profile.xml')) for name in names]


def generate_launch_description():
    nav2_bringup = get_package_share_directory('nav2_bringup')
    params = RewrittenYaml(
        source_file=nav2_params_with_dock(nav2_bringup),
        param_rewrites={**LOOPBACK_PARAMS, **BT_NAVIGATOR_PARAMS}, convert_types=True)

    simulation = IncludeLaunchDescription(
        PythonLaunchDescriptionSource(
            os.path.join(nav2_bringup, 'launch', 'tb4_loopback_simulation.launch.py')),
        launch_arguments={'use_rviz': 'False', 'params_file': params,
                          'autostart': 'False'}.items())

    joint_states = Node(
        package='joint_state_publisher', executable='joint_state_publisher',
        parameters=[{'use_sim_time': True}], output='screen')

    walls = ExecuteProcess(
        cmd=['python3', str(HERE / 'map_walls.py')], name='map_walls', output='screen')

    rviz = Node(
        package='rviz2', executable='rviz2', arguments=['-d', str(HERE / 'demo_view.rviz')],
        additional_env=rviz_env(), output='screen')

    recorder = ExecuteProcess(
        cmd=['ros2', 'bag', 'record', '--snapshot-mode', *recorder_options(), '-s', 'mcap',
             '-o', LaunchConfiguration('bag_dir'), '--use-sim-time'],
        name='rosbag2_recorder', output='screen')

    start_nav2 = ExecuteProcess(
        cmd=['python3', str(HERE / 'start_nav2.py')], name='start_nav2', output='screen')

    return LaunchDescription([
        *fastdds_profile(),
        DeclareLaunchArgument(
            'bag_dir', default_value=default_bag_dir(),
            description="Directory for the recorder's bags; must not exist yet"),
        simulation, joint_states, walls, rviz, recorder, start_nav2])
