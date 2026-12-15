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

"""Draw the occupied cells of /map as 3D wall blocks for RViz.

RViz draws an occupancy grid as a flat image. This node turns every occupied
cell into a block (one CUBE_LIST marker on /map_walls, latched), so the demo's
3D view shows walls, pillars and shelves instead of black pixels.
"""

from geometry_msgs.msg import Point
from nav_msgs.msg import OccupancyGrid
import rclpy
from rclpy.qos import DurabilityPolicy, QoSProfile, ReliabilityPolicy
from std_msgs.msg import ColorRGBA
from visualization_msgs.msg import Marker

WALL_HEIGHT = 0.5  # m
OCCUPIED = 65      # map_server's default occupied threshold (0.65), in percent
WALL_COLOR = ColorRGBA(r=0.80, g=0.75, b=0.66, a=1.0)  # light beige: the black robot stands out


def walls_marker(grid):
    """Return a CUBE_LIST marker with one block per occupied cell of grid."""
    info = grid.info
    res, width = info.resolution, info.width
    ox, oy = info.origin.position.x, info.origin.position.y
    marker = Marker()
    marker.header.frame_id = grid.header.frame_id or 'map'
    marker.ns, marker.id = 'walls', 0
    marker.type, marker.action = Marker.CUBE_LIST, Marker.ADD
    marker.pose.orientation.w = 1.0
    marker.scale.x = marker.scale.y = res
    marker.scale.z = WALL_HEIGHT
    marker.color = WALL_COLOR
    for i, value in enumerate(grid.data):
        if value >= OCCUPIED:
            marker.points.append(Point(x=ox + (i % width + 0.5) * res,
                                       y=oy + (i // width + 0.5) * res,
                                       z=WALL_HEIGHT / 2))
    return marker


def main():
    rclpy.init()
    node = rclpy.create_node('map_walls')
    latched = QoSProfile(depth=1, durability=DurabilityPolicy.TRANSIENT_LOCAL,
                         reliability=ReliabilityPolicy.RELIABLE)
    pub = node.create_publisher(Marker, 'map_walls', latched)

    def on_map(grid):
        marker = walls_marker(grid)
        pub.publish(marker)
        node.get_logger().info(f'{len(marker.points)} wall cells')

    node.create_subscription(OccupancyGrid, '/map', on_map, latched)
    try:
        rclpy.spin(node)
    except KeyboardInterrupt:
        pass
    finally:
        node.destroy_node()
        rclpy.try_shutdown()


if __name__ == '__main__':
    main()
