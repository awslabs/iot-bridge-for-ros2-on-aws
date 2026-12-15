# Allowlists

A bridge bridges only what its allowlist lists. The allowlists of all four bridges come from one
JSON file, the **allowlists file**, normally the same on every robot of a fleet and shipped with its
software. To change what a bridge does, ship a new version of the file and restart the bridge.

## The allowlists file

The file is shipped with the robot's software (any OTA or deployment tool; under Greengrass the
component's `AllowlistsFile`). It is separate from the per-device [params file](connection.md#connection-parameters),
which holds the connection settings written at provisioning. Each section holds a bridge's
`allowlist`, in the formats of the [topics](topics-bridge.md#allowlist),
[parameters](parameters-bridge.md#allowlist), [services](services-bridge.md#allowlist) and
[actions](actions-bridge.md#allowlist-and-job-documents) bridges; a section left out is an empty
allowlist:

```json
{
  "topics": {
    "allowlist": [
      {
        "from_ros_topic": "/odom",
        "iot_topic": "telemetry/{thing}/odom"
      }
    ]
  },
  "services": {
    "allowlist": [
      {
        "ros_service": "/rosbag2_recorder/snapshot",
        "ros_type": "rosbag2_interfaces/srv/Snapshot"
      }
    ]
  },
  "actions": {
    "allowlist": [
      {
        "ros_action": "/navigate_to_pose",
        "ros_type": "nav2_msgs/action/NavigateToPose"
      }
    ]
  },
  "parameters": {
    "allowlist": [
      {
        "ros_node": "/controller_server",
        "parameters": [
          "FollowPath.vx_max"
        ]
      }
    ]
  }
}
```

```
ros2 launch aws_iot_bridge aws_iot_bridge.launch.py params_file:=<params>.yaml \
    allowlists_file:=<allowlists>.json
```

The bridge reads the file at start (a new version applies when the bridge restarts) and never
writes it. Keep it in version control with the rest of the robot's software, so what each robot
bridges is reviewed and known. A file that is missing or not valid is logged as an error, and the
bridge starts with empty allowlists. An entry that cannot be applied (an unknown key, a value of the
wrong type, a name listed twice) is skipped with a warning, and the bridge applies the others. At
start each bridge logs how many entries the file's section has and how many it applied (see
[Running](running.md#logging)). `demo/allowlists.json` is the demo's, a worked example for a Nav2
robot.

The file also has a section for the [ROS bag uploader](rosbag-uploader.md#bag-directories),
`rosbag_uploader`, which is not an allowlist of ROS entities but of directories: the uploader
uploads only bags in its `bag_directories`, and nothing without them.

```json
{
  "rosbag_uploader": {
    "bag_directories": ["/var/lib/robot/bags"]
  }
}
```

## Names

Names the bridge reads (shadow names, config keys, payload fields) are lower_snake_case, as ROS
names are. Names of AWS resources use dashes, as S3 requires: things, buckets, stacks, and the IoT
Commands in this repository (`rosbag-upload`; an IoT Command resource's ID is its Command name). A
name combining two joins them with a dash (`my-robot-rosbag-upload`). Use absolute ROS names in
allowlists: a relative one resolves inside the bridge's namespace. The services, parameters and
actions bridges refuse a relative name, and so does the topics bridge for a `to_ros_topic`; it only
warns about a relative `from_ros_topic`. The services, parameters and topics (to ROS) bridges also
refuse everything in the bridge's namespace.
