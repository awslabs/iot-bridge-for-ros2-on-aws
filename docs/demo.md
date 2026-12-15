# Demo: a simulated TurtleBot 4 with Nav2

`demo/` drives a simulated TurtleBot 4 running stock Nav2 from the
[AWS IoT console](https://console.aws.amazon.com/iot/home), with every node of the bridge. It is the
quickest way to see what the package does; the package does not depend on it.

| File | What it is |
|---|---|
| `demo/turtlebot4/sim_bringup.launch.py` | Nav2's loopback simulation (no Gazebo, no physics) on Nav2's depot map, RViz with a 3D view of the robot and the depot, and a snapshot-mode rosbag2 recorder (`/rosbag2_recorder`) that keeps the last minute or so of `/odom`, `/scan`, `/plan`, `/tf` and `/cmd_vel` in memory |
| `demo/turtlebot4/fastdds_profile.xml` | The Fast DDS profile the launch file makes the default (unless you set a profiles file yourself): with Fast DDS's default fixed pool of send buffers, Nav2's container (one thread per node) can deadlock after a few minutes, its nodes vanishing from the ROS graph; the profile lets the pool grow |
| `demo/cloud-stack.yaml` | CloudFormation: the demo's IoT Commands (the ROS bag uploader's three operations, then one per allowlisted service) and a private S3 bucket for the bags, the map and the Job documents |
| `demo/job-documents/` | One Job document per allowlisted action, and a looping patrol |
| `demo/allowlists.json` | The [allowlists file](allowlists.md): what the bridge bridges for the demo |
| `demo/provision.py` | Deploys that stack (the Commands, the [IoT policy](iot-policy.md) and the bucket), copies the Job documents into the bucket, and creates the thing `ros2-bridge-demo`, its certificate (attached to the policy), and a params file for the bridge |

## Prerequisites

The demo runs from a clone of this repository, on Ubuntu with ROS 2. The commands show Jazzy:
with Lyrical, replace `jazzy` with `lyrical`.

### The bridge

Build the bridge in the clone, from the repository root (see
[Building from source](build.md#building-from-source)):

```
source /opt/ros/jazzy/setup.bash
rosdep install --from-paths . --ignore-src -y
colcon build
```

`colcon build` puts the built packages in `install/`. Its `install/setup.bash` adds them to the
environment, as `/opt/ros/jazzy/setup.bash` does for ROS 2 itself, so source both in the terminal
that launches the bridge, or ROS does not find the package `aws_iot_bridge`:
`source /opt/ros/jazzy/setup.bash && source install/setup.bash`.

### ROS 2 packages for the simulation

```
sudo apt install ros-jazzy-nav2-bringup ros-jazzy-nav2-loopback-sim \
    ros-jazzy-nav2-minimal-tb4-description ros-jazzy-joint-state-publisher \
    ros-jazzy-rviz2 ros-jazzy-rosbag2-storage-mcap
```

### boto3, in a Python venv

`provision.py` needs [boto3](https://docs.aws.amazon.com/boto3/latest/guide/quickstart.html) and
PyYAML. Install boto3 in a venv with the system site-packages, which gives it ROS 2's PyYAML
(`.venv` is git-ignored):

```
python3 -m venv --system-site-packages .venv
source .venv/bin/activate
pip install "boto3>=1.35.63"
```

1.35.63 is the first boto3 with the exclusive thing attachment the script uses; Ubuntu 24.04's
`python3-boto3` (1.34) is older.

### AWS credentials

[Credentials](https://docs.aws.amazon.com/boto3/latest/guide/credentials.html) that boto3 finds
(environment variables, a profile in `~/.aws`, IAM Identity Center),
for the account and region to run the demo in. Run it in a sandbox account, never in one with
production robots or data. `provision.py` uses AWS IoT (control and data plane), CloudFormation
(which creates the stack's Commands and bucket with your credentials), Amazon S3 and STS, and
creates no IAM users or roles. The demo itself then creates Jobs, starts Commands, writes shadows
and presigns S3 URLs. The AWS managed policies `AWSIoTFullAccess`, `AWSCloudFormationFullAccess`
and `AmazonS3FullAccess` together cover all of it, but they grant far more than the demo uses:
control of every thing, Job, Command and bucket in the account.

## Running it

### Provisioning

From the repository root, with the venv active, for the account and region of your credentials
(or `--region`):

```
python demo/provision.py [--region <region>]    # safe to re-run
```

It deploys the stack, copies the Job documents into the bucket and creates the thing, then prints
the bucket's name and the commands below. It writes the thing's credentials and the bridge's params
file to `.thing-credentials/ros2-bridge-demo/` (git-ignored):

| File | What it is |
|---|---|
| `certificate.pem.crt`, `private.pem.key` | The thing's certificate and private key (the key readable only by you); AWS cannot return the key again, so keep the directory while the thing exists |
| `AmazonRootCA1.pem` | The Amazon root CA, to verify AWS IoT Core's server certificate |
| `params.yaml` | The [connection parameters](connection.md#connection-parameters): your account's IoT endpoint, the thing name and the absolute paths of the three files above |

Re-running it reuses the certificate and rewrites `params.yaml`; `--delete` removes the directory
(see [Resetting and removing](#resetting-and-removing)).

### Running the simulation

In a terminal of its own, from the repository root:

```
source /opt/ros/jazzy/setup.bash
ros2 launch ./demo/turtlebot4/sim_bringup.launch.py
```

RViz opens with a 3D view of the depot; Nav2 starts once the simulator runs, with the robot at the
map origin, and the robot is ready once the launch's `start_nav2` process exits with code 0.

### Running the bridge

In another terminal, from the repository root:

```
source /opt/ros/jazzy/setup.bash && source install/setup.bash
ros2 launch aws_iot_bridge aws_iot_bridge.launch.py \
    params_file:=.thing-credentials/ros2-bridge-demo/params.yaml \
    allowlists_file:=demo/allowlists.json
```

Once it is connected, `ros2 topic echo /aws_iot_bridge/connected` shows `true`.

### Using the bridge

Each step names what to do in the [AWS IoT console](https://console.aws.amazon.com/iot/home) and
the same with the AWS CLI. For the CLI, set these once in a terminal at the repository root, with
the CLI's region the one you provisioned in:

```
THING=ros2-bridge-demo
THING_ARN=$(aws iot describe-thing --thing-name $THING --query thingArn --output text)
REGION=$(cut -d: -f4 <<< $THING_ARN)
ACCOUNT=$(cut -d: -f5 <<< $THING_ARN)
COMMANDS=arn:aws:iot:$REGION:$ACCOUNT:command/ros2-bridge-demo
BUCKET=ros2-bridge-demo-$ACCOUNT-$REGION
JOBS_ENDPOINT=https://$(aws iot describe-endpoint --endpoint-type iot:Jobs --query endpointAddress --output text)
```

A Job document names the action and its goal (`{"ros_action": ..., "goal": ...}`):
`demo/job-documents/` has one per allowlisted action, and `provision.py` copies them into the
bucket. In the console, a Job is a custom Job for the thing, with the job file
`s3://ros2-bridge-demo-<account>-<region>/job-documents/<document>.json`. Each Job needs a new ID.

#### 1. A patrol as a Job ([Actions ↔ Jobs](actions-bridge.md))

Create a Job from `follow_waypoints.json`:

```
aws iot create-job --job-id patrol-1 --targets $THING_ARN \
    --document file://demo/job-documents/follow_waypoints.json \
    --timeout-config inProgressTimeoutInMinutes=10
```

The robot drives a patrol through five waypoints, back to where it started. The execution's status
details show the current waypoint, and it ends `SUCCEEDED`:

```
aws iot describe-job-execution --job-id patrol-1 --thing-name $THING
```

The Job is the cloud's way of doing what this does on the robot: the Job document's `goal` is the
action goal (here passed with [jq](https://jqlang.org/), `sudo apt install jq`):

```
jq .goal demo/job-documents/follow_waypoints.json | ros2 action send_goal --stdin --feedback /follow_waypoints nav2_msgs/action/FollowWaypoints
```

The bridge sends that goal for the Job, reports the action's feedback in the execution's status
details and its result when it ends.

#### 2. A goal from the cloud ([Topics ↔ IoT Core](topics-bridge.md))

With the robot idle, publish a goal to `cmd/ros2-bridge-demo/goal_pose`, in the console's
[MQTT test client](https://docs.aws.amazon.com/iot/latest/developerguide/view-mqtt-messages.html).
The bridge publishes it on the ROS topic `/goal_pose`, as the message type Nav2 subscribes with
(fields left out keep their defaults):

```json
{
  "header": {
    "frame_id": "map"
  },
  "pose": {
    "position": {
      "x": 5.0,
      "y": -1.0
    },
    "orientation": {
      "w": 1.0
    }
  }
}
```

or with the CLI:

```
aws iot-data publish --topic cmd/$THING/goal_pose --cli-binary-format raw-in-base64-out \
    --payload '{"header": {"frame_id": "map"}, "pose": {"position": {"x": 5.0, "y": -1.0}, "orientation": {"w": 1.0}}}'
```

The robot drives there, as with RViz's 2D Goal Pose (about 5 m from the start: some 11 s). A goal
published while a Job's action runs would preempt it, so this step comes before the next.

#### 3. A patrol that keeps going ([Actions ↔ Jobs](actions-bridge.md))

`follow_waypoints_loop.json` is the same patrol with `"number_of_loops": 1000` (Nav2 drives it 1001
times, the better part of a day). Create its Job without an in-progress timeout:

```
aws iot create-job --job-id patrol-loop-1 --targets $THING_ARN \
    --document file://demo/job-documents/follow_waypoints_loop.json
```

The robot keeps driving through the next steps, until step 9 cancels the Job. A waypoint the robot
cannot reach is skipped (the demo's Nav2 sets the waypoint follower's `stop_on_failure` to false).

#### 4. Telemetry from the robot ([Topics ↔ IoT Core](topics-bridge.md))

In the console's [MQTT test client](https://docs.aws.amazon.com/iot/latest/developerguide/view-mqtt-messages.html),
subscribe to `telemetry/ros2-bridge-demo/odom`. While the robot drives, the bridge publishes its
odometry there as JSON (`nav_msgs/msg/Odometry`, field for field): its position in
`pose.pose.position`, its speed in `twist.twist`. The simulation publishes `/odom` far more often,
but the bridge sends at most one message a second for a row without a `throttle_hz` of its own, and
nothing while the robot stands still, since the simulation then publishes nothing. `/scan` is
bridged the same way, to `telemetry/ros2-bridge-demo/scan`. (The AWS CLI cannot subscribe to MQTT
topics.)

#### 5. A parameter in a shadow ([Parameters ↔ Shadows](parameters-bridge.md))

The thing's `controller_server` shadow holds the allowlisted parameters of Nav2's
`/controller_server` node, `FollowPath.vx_max` (its maximum forward speed, 0.5 m/s) and
`FollowPath.wz_max`, with their current values in `reported`. Set `desired` `FollowPath.vx_max` to
0.2:

```
aws iot-data update-thing-shadow --thing-name $THING --shadow-name controller_server \
    --cli-binary-format raw-in-base64-out \
    --payload '{"state": {"desired": {"FollowPath.vx_max": 0.2}}}' /dev/null
```

The robot slows down, and the shadow's `reported` follows. Set it back to 0.5 the same way.

The costmaps are shadows too. Widen the global costmap's inflation around the walls from 0.7 to
1.0 m:

```
aws iot-data update-thing-shadow --thing-name $THING --shadow-name global_costmap_global_costmap \
    --cli-binary-format raw-in-base64-out \
    --payload '{"state": {"desired": {"inflation_layer.inflation_radius": 1.0}}}' /dev/null
```

In RViz the coloured band along the walls widens, and the planned path keeps further from them.
Set it back to 0.7 the same way.

#### 6. A tour of Commands ([Services ↔ Commands](services-bridge.md))

The simulation runs a rosbag2 recorder, `/rosbag2_recorder`, in snapshot mode: it keeps the last
minute or so of `/odom`, `/scan`, `/plan`, `/tf` and `/cmd_vel` in memory, and writes it to a bag
only when asked. Its services each have a Command in the demo stack. On the robot, one is:

```
ros2 service call /rosbag2_recorder/is_paused rosbag2_interfaces/srv/IsPaused
```

From the cloud, define a shell function that runs a Command, waits for it to finish and shows its
status and result (the service's response):

```
run_command() {
  local id status
  id=$(aws iot-jobs-data start-command-execution --endpoint-url $JOBS_ENDPOINT \
      --command-arn $COMMANDS-$1 --target-arn $THING_ARN --execution-timeout-seconds 15 \
      --query executionId --output text) || return
  while status=$(aws iot get-command-execution --target-arn $THING_ARN --execution-id $id \
      --query status --output text) && [[ $status == CREATED || $status == IN_PROGRESS ]]; do
    sleep 1
  done
  aws iot get-command-execution --target-arn $THING_ARN --execution-id $id --include-result \
      --query '{status: status, statusReason: statusReason, result: result}'
}
```

(in the console: Remote commands, the Command, Run command, then the execution). Ask whether the
recorder is paused: `SUCCEEDED`, with `{"paused":false}` as its result:

```
run_command rosbag-is-paused
```

Pause it, and ask again (`{"paused":true}`):

```
run_command rosbag-pause
```

```
run_command rosbag-is-paused
```

Resume it, and ask again (`{"paused":false}`), so it records the next step's minute:

```
run_command rosbag-resume
```

```
run_command rosbag-is-paused
```

#### 7. The last minute, to S3 ([ROS bag uploader](rosbag-uploader.md))

The uploader uploads only bags in the directories that the `rosbag_uploader` section of
`demo/allowlists.json` names: `/tmp/ros2-bridge-demo/bags`, where the simulation's recorder writes
by default. If you give the simulation launch another `bag_dir:=` (or `TMPDIR` is set), add its
parent directory there and restart the bridge.

The Command `ros2-bridge-demo-rosbag-snapshot-and-upload` takes a presigned PUT URL for the demo
bucket. The AWS CLI cannot make one; boto3 can (in the venv, signed with SigV4: see
[Creating the IoT Commands](services-bridge.md#creating-the-iot-commands)):

```
URL=$(python3 -c "import boto3; from botocore.config import Config; print(boto3.client('s3', region_name='$REGION', config=Config(signature_version='s3v4')).generate_presigned_url('put_object', Params={'Bucket': '$BUCKET', 'Key': 'bags/demo-1.mcap'}, ExpiresIn=3600))")
```

While the robot drives, run the Command with it (in the console: the Command, Run command, with the
URL as `s3_presigned_url`):

```
EXECUTION=$(aws iot-jobs-data start-command-execution --endpoint-url $JOBS_ENDPOINT \
    --command-arn $COMMANDS-rosbag-snapshot-and-upload --target-arn $THING_ARN \
    --parameters "{\"s3_presigned_url\": {\"S\": \"$URL\"}}" --execution-timeout-seconds 60 \
    --query executionId --output text)
```

The execution `SUCCEEDED`, and the last minute of the drive is in the bucket as an MCAP file:

```
aws iot get-command-execution --target-arn $THING_ARN --execution-id $EXECUTION --include-result
```

```
aws s3 ls s3://$BUCKET/bags/
```

#### 8. A fault in `/diagnostics` ([Diagnostics reporter](diagnostics-reporter.md))

The simulation has no hardware, so nothing in it reports faults. Instead, publish diagnostics for a
made-up component, the left wheel motor, as a driver on a real robot would. In a terminal with ROS
2 sourced, report it as OK first (`level` is a ROS `byte`, so it is given in base64: `AA==` is OK,
`AQ==` WARN):

```
ros2 topic pub --times 3 /diagnostics diagnostic_msgs/msg/DiagnosticArray \
  '{status: [{level: !!binary AA==, name: "left wheel motor", hardware_id: "create3", message: "OK"}]}'
```

Within about 10 s the thing's `aws_iot_bridge_diagnostics` shadow lists it at OK, next to Nav2's
two lifecycle managers:

```
aws iot-data get-thing-shadow --thing-name $THING \
    --shadow-name aws_iot_bridge_diagnostics /dev/stdout
```

Now simulate a fault:

```
ros2 topic pub --times 3 /diagnostics diagnostic_msgs/msg/DiagnosticArray \
  '{status: [{level: !!binary AQ==, name: "left wheel motor", hardware_id: "create3", message: "Motor temperature high"}]}'
```

The component goes to WARN, with its message, and so does `overall`. It stays WARN after the
messages stop: the shadow holds each component's last report. Clear it by reporting OK again (the
first command).

#### 9. Cancel a Job: the robot stops ([Actions ↔ Jobs](actions-bridge.md))

Cancel the looping patrol's execution, with force (it is `IN_PROGRESS`):

```
aws iot cancel-job-execution --job-id patrol-loop-1 --thing-name $THING --force
```

The robot stops, and AWS marks the execution `CANCELED`.

## More to try

`demo/allowlists.json` also allows more than the steps above use:

- Actions: `spin.json`, `backup.json`, `navigate_through_poses.json`, and `dock_robot.json` /
  `undock_robot.json` (the simulation has one dock, `home_dock`, 2 m east of the start: the robot
  drives to the pose 0.7 m in front of it, then onto it; undocking backs it off to that pose).
- Services: each has a Command in the demo stack (`run_command` from step 6 runs the static
  ones, and those whose parameters all have defaults): `ros2-bridge-demo-clear-local-costmap` and
  `-clear-global-costmap`; `-clear-around-local-costmap` (clears a square `reset_distance` metres
  wide around the robot, 1.0 by default, 0.5 to 5.0 allowed); `-rosbag-snapshot`
  (a bag on the robot, not uploaded); `-is-navigation-active` and `-manage-navigation-nodes`
  (`command` 1 pauses Nav2's navigation, 2 resumes it; pausing aborts a running goal and its Job,
  and while paused `-is-navigation-active` reports `FAILED`, `SERVICE_REPORTED_FAILURE`: the
  service answers `"success": false`); and `-get-map`, whose response (the whole map) is too large
  for a Command result: it takes a `response_s3_presigned_url` and the response lands in S3 as JSON
  (`map.info` and the occupancy grid `map.data`), so give the URL a `.json` key, e.g. `maps/map.json`.
- Parameters (each node's shadow): `/controller_server` also `FollowPath.wz_max`;
  `/velocity_smoother` `max_velocity` (it caps the speed too, so raising `FollowPath.vx_max` above
  0.5 needs it raised as well; write it as doubles, e.g. `[0.8, 0.0, 2.0]`);
  `/local_costmap/local_costmap` `inflation_layer.inflation_radius` (RViz shows the costmap
  change); and every parameter of
  `/waypoint_follower`.
- Topics to the robot: `cmd/ros2-bridge-demo/initialpose` (a
  `geometry_msgs/msg/PoseWithCovarianceStamped`: in the simulation it moves the robot there) and
  `cmd/ros2-bridge-demo/speed_limit` (a `nav2_msgs/msg/SpeedLimit`).

## Resetting and removing

`provision.py` does not touch the parameter shadows: set `FollowPath.vx_max` of the
`controller_server` shadow back to 0.5 yourself.
`python demo/provision.py --delete` removes everything it created (it empties the bucket first). A
deleted Command stays "pending deletion" for some hours, so wait before provisioning again in that
region.

With rosbag2 older than 0.33.1 (Jazzy) the recorder's buffer is bounded in bytes (4 MB, about 75 s
of driving) and the bags do not hold `/tf_static`; newer rosbag2 keeps exactly 60 s and repeats
`/tf_static` into every bag.

The simulation is CPU-hungry: on a laptop, use the operating system's best-performance power mode
and close other heavy applications, or Nav2's controller can miss its rate and abort goals.
