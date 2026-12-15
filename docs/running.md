# Running the bridge

## The launch file

The package's executable, `aws_iot_bridge`, runs the connection node plus the nodes you name (all
of them if you name none) in one process; they share a single MQTT connection. The launch file runs
it:

```
ros2 launch aws_iot_bridge aws_iot_bridge.launch.py params_file:=<params>.yaml \
    allowlists_file:=<allowlists>.json
ros2 launch aws_iot_bridge aws_iot_bridge.launch.py params_file:=<params>.yaml \
    enable_actions_bridge:=false enable_rosbag_uploader:=false
```

| Argument | Default | Meaning |
| --- | --- | --- |
| `params_file` | none | The [connection parameters](connection.md#connection-parameters) |
| `allowlists_file` | none | The [allowlists file](allowlists.md); without it the bridges start with empty allowlists and the uploader has no [bag directories](rosbag-uploader.md#bag-directories) |
| `enable_<node>` | `true` | Run that node (`topics_bridge`, `parameters_bridge`, `services_bridge`, `actions_bridge`, `rosbag_uploader`, `diagnostics_reporter`) |
| `namespace` | `aws_iot_bridge` | The nodes' namespace (relative) |
| `log_level` | the ROS default (`info`) | The [log level](#logging) of every node of the package |

The namespace is relative: include the launch file under `PushRosNamespace('robot1')` and the nodes
become `/robot1/aws_iot_bridge/<node>`.

Every node is also a composable component (`ros2 component types aws_iot_bridge`), so you can load
the connection node plus the nodes you want into a container of your own instead. Load the
connection node first. The launch file does not use a container: `ros2 launch` loads components one
at a time and waits for each reply with no timeout, so a single lost reply (a known Fast DDS service
discovery race, [ros2/rmw_fastrtps#392](https://github.com/ros2/rmw_fastrtps/issues/392)) leaves
the bridge connected but with only the connection node.

## Without the launch file

The executable takes the nodes to run as arguments (`topics_bridge`, `parameters_bridge`,
`services_bridge`, `actions_bridge`, `rosbag_uploader`, `diagnostics_reporter`; all of them if
none), for example the topics bridge alone:

```
ros2 run aws_iot_bridge aws_iot_bridge topics_bridge --ros-args --params-file <params>.yaml
```

To put the nodes under your own namespace this way, pass the full path,
`-r __ns:=/robot1/aws_iot_bridge`, because `__ns` *replaces* the namespace rather than nesting
under it.

Don't run the bridge twice for the same thing at once: each is a separate connection with the same
MQTT client ID (the thing name), and AWS IoT disconnects the older one.

## Logging

Each node's log tag is its node name in dotted form (`/aws_iot_bridge/connection` logs as
`aws_iot_bridge.connection`). ROS loggers are hierarchical, so
`--ros-args --log-level aws_iot_bridge:=debug` turns on debug output for every node of the package
at once (plus the transport's own `aws_iot_bridge.transport` logger); with the launch file,
`log_level:=debug`.

| Level | What |
| --- | --- |
| INFO (the default) | The version and transport at start; connected; each bridge's allowlist: the entries of its section of the allowlists file, and how many it applied; topic rows becoming active; each Job started and SUCCEEDED, each Command SUCCEEDED (services, rosbag listings and uploads); parameters set from a shadow or changed on the robot; a Job cancelled from the cloud |
| WARN | What did not work: a Job or Command FAILED (with the reason code), a parameter value not set, an allowlist entry skipped, a publish or subscription refused by AWS IoT, a disconnect, a message that does not fit its ROS type |
| ERROR | The bridge itself in trouble: an unreadable allowlists file, an exception caught in a callback, a cancelled action that does not stop |
| DEBUG | The transport's traffic: every SUBSCRIBE, SUBACK, UNSUBSCRIBE and received message (not each message sent to the cloud, which would flood the log); a publish attempted while offline |
