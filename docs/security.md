# Security model

The bridge sits between AWS IoT, which authenticates every device and every call, and the robot's
ROS 2 graph, which is as secure as you configure it.

## The cloud side

The bridge builds on the security controls of AWS IoT, in layers, under the
[shared responsibility model](https://aws.amazon.com/compliance/shared-responsibility-model/):

1. **Device authentication:** each robot authenticates to AWS IoT Core with its own X.509
   certificate, attached to its thing exclusively.
2. **Device authorization:** the robot's [IoT policy](iot-policy.md) grants least privilege. With
   thing policy variables one policy serves the whole fleet, while each robot reaches only its own
   topics.
3. **The allowlists file:** the bridge exposes only the topics, services, actions and parameters
   that the robot's allowlists file lists (below).
4. **No long-term AWS credentials on the robot:** uploads go to Amazon S3 presigned URLs, so the
   robot needs no IAM credentials. Give a presigned URL an expiry just long enough to complete its
   upload, since a URL passed as a Command parameter can be read back from the execution (a Job's
   result URL must still be valid when its action ends).

What the cloud can do on a robot is set by the allowlists file on the robot, so by whoever may
change the robot's software:

- **The allowlists file is the boundary.** The cloud can reach only the ROS topics, services,
  actions and nodes in the robot's [allowlists file](allowlists.md), which the bridge reads when it
  starts. Nothing the cloud sends changes it: to widen it, a new file has to be shipped to the
  robot and the bridge restarted, so control the file as you control the rest of the robot's
  software (for example in version control, deployed by your OTA or Greengrass deployments). An
  entry exposes that interface to anyone who may send a Command or a Job to the robot, update its
  parameter shadows, or publish to its topics in AWS IoT. One exception: a rosbag uploader Command
  names its recorder (`recorder_node`), so it can ask any node's `snapshot` service, of type
  `rosbag2_interfaces/srv/Snapshot` only, for a snapshot.
- **The bridge's own nodes are out of reach:** the [services bridge](services-bridge.md) refuses
  every service in its own namespace, the [parameters bridge](parameters-bridge.md) every node
  in it, and the [topics bridge](topics-bridge.md) every topic in it to ROS, so the cloud cannot
  stop or reconfigure the bridge, nor publish as it. Nor can the cloud publish on the topics the
  bridge reads (`/parameter_events`, `/diagnostics`). The bridge's own parameters (the
  connection settings, `allowlists_file`) are read-only: they take their values at start and refuse
  any later change.
- **Uploads go to S3 only, and only bags from the bag directories** (the
  [uploader](rosbag-uploader.md#bag-directories)), and data from the cloud is converted into ROS
  messages strictly: unknown fields and wrong types are refused.

### Who may control a robot from the cloud

Under the [shared responsibility model](https://aws.amazon.com/compliance/shared-responsibility-model/),
who may act on your robots through AWS IoT is yours to decide: with IAM for people and services,
and with the IoT policies of other devices (a device whose policy allows `iot:Publish` on a robot's
shadow topics can change its shadows too). Within the allowlists file, these permissions are the
only control on who may use what it exposes. Treat these actions as robot-control permissions, and
grant them only to the principals that operate the fleet, scoped to the things they operate:

| Action | What it lets a principal do to a robot |
| --- | --- |
| `iot:UpdateThingShadow`, `iot:DeleteThingShadow`, and `iot:Publish` on the thing's `$aws/things/<thing>/shadow/` topics | Set the parameters of the nodes the parameters bridge mirrors (parameter shadows) |
| `iot:StartCommandExecution`, `iot:CreateCommand` and `iot:UpdateCommand` | Call an allowlisted service, list the bags in the uploader's bag directories, or upload a bag from them (and delete it) |
| `iot:CreateJob`, `iot:AssociateTargetsWithJob`, and `iot:AddThingToThingGroup` for the groups that Jobs target | Run an allowlisted action |
| `iot:CancelJob`, `iot:CancelJobExecution`, `iot:DeleteJob`, `iot:DeleteJobExecution` | Stop an action |
| `iot:Publish` on the topics of its `to_ros_topic` rows, and `iot:SendDirectMessage` (scoped by its `client` resource and the `iot:Topic` condition key) | Publish on those ROS topics |
| `greengrass:CreateDeployment`, when the bridge runs as a Greengrass component | Deploy a new allowlists file, or any other software, to the robot |

The bridge takes the service to call from a Command's payload, not from the Command's ID, so a
principal that may create or update Commands can call any allowlisted service, whatever Command IDs
it may start.

The bridge checks that an upload URL (a bag, a listing of bags, a service response, an action
result) is a presigned Amazon S3 URL, not whose bucket it is in: the principal that starts the
Command or creates the Job chooses where the data goes, in its own account or another. So these
permissions also decide who may take a robot's bags and results out of your account. For action
results, a Job can instead use the [upload placeholder](actions-bridge.md#status-feedback-and-result),
so that AWS IoT Jobs signs the URL with a role you choose and its policy limits the buckets.

On every thing in the account, the AWS managed policy `AWSIoTFullAccess` grants all of these,
`AWSIoTDataAccess` the shadow actions and `iot:Publish`, and `AWSIoTConfigAccess` the Job and thing
group ones. Through the shadow API, IAM cannot narrow `iot:UpdateThingShadow` to some of a thing's
named shadows: the [Service Authorization Reference](https://docs.aws.amazon.com/service-authorization/latest/reference/list_awsiot.html)
gives it only the thing as its resource, so a principal that may update one of a robot's shadows
that way may update all of them: every parameter shadow, and the diagnostics shadow. Over MQTT,
`iot:Publish` on `$aws/things/<thing>/shadow/name/<shadow>/update` can name one shadow.

An example policy for a principal that operates two robots, `robot-1` and `robot-2`: it may read
and update their shadows, start the Commands whose IDs begin with `my-fleet-` (and create none),
create Jobs for the two robots,
follow what it starts and cancel its Job executions, and publish on the robots' to-ROS topics,
under `cmd/<thing>/` (the prefix of the recommended [IoT policy](iot-policy.md), apart from the
`telemetry/<thing>/` topics the robots publish). Replace `REGION` and `ACCOUNT`. A
Command execution needs both the Command and the thing allowed, a Job both the job and its targets:

```json
{
  "Version": "2012-10-17",
  "Statement": [
    {
      "Sid": "ShadowsOfTheseRobots",
      "Effect": "Allow",
      "Action": [
        "iot:GetThingShadow",
        "iot:UpdateThingShadow"
      ],
      "Resource": [
        "arn:aws:iot:REGION:ACCOUNT:thing/robot-1",
        "arn:aws:iot:REGION:ACCOUNT:thing/robot-2"
      ]
    },
    {
      "Sid": "CommandsToTheseRobots",
      "Effect": "Allow",
      "Action": "iot:StartCommandExecution",
      "Resource": [
        "arn:aws:iot:REGION:ACCOUNT:command/my-fleet-*",
        "arn:aws:iot:REGION:ACCOUNT:thing/robot-1",
        "arn:aws:iot:REGION:ACCOUNT:thing/robot-2"
      ]
    },
    {
      "Sid": "CommandResultsOfTheseRobots",
      "Effect": "Allow",
      "Action": "iot:GetCommandExecution",
      "Resource": [
        "arn:aws:iot:REGION:ACCOUNT:thing/robot-1",
        "arn:aws:iot:REGION:ACCOUNT:thing/robot-2"
      ]
    },
    {
      "Sid": "JobsForTheseRobots",
      "Effect": "Allow",
      "Action": [
        "iot:CreateJob",
        "iot:CancelJobExecution",
        "iot:DescribeJobExecution"
      ],
      "Resource": [
        "arn:aws:iot:REGION:ACCOUNT:job/*",
        "arn:aws:iot:REGION:ACCOUNT:thing/robot-1",
        "arn:aws:iot:REGION:ACCOUNT:thing/robot-2"
      ]
    },
    {
      "Sid": "ToRosTopicsOfTheseRobots",
      "Effect": "Allow",
      "Action": "iot:Publish",
      "Resource": [
        "arn:aws:iot:REGION:ACCOUNT:topic/cmd/robot-1/*",
        "arn:aws:iot:REGION:ACCOUNT:topic/cmd/robot-2/*"
      ]
    }
  ]
}
```

Within the robots' allowlists files, this principal may set every parameter the robots mirror,
start the Commands whose IDs begin with `my-fleet-`, run any allowlisted action, and publish on
the to-ROS topics under `cmd/<thing>/`. It cannot reach anything the files do not list.
For a principal that should set the parameters of only some nodes, leave out
`iot:UpdateThingShadow` and have it update those parameter shadows over MQTT instead:
`iot:Connect`, and `iot:Publish` on their update topics only
(`$aws/things/<thing>/shadow/name/<node shadow>/update`).

To target a [thing group](https://docs.aws.amazon.com/iot/latest/developerguide/thing-groups.html)
with Jobs, add `thinggroup/<name>` to the resources for `iot:CreateJob` (`iot:CancelJobExecution`
and `iot:DescribeJobExecution` still take the things), and keep `iot:AddThingToThingGroup` for that
group with whoever manages the fleet. A Job from a
[job template](https://docs.aws.amazon.com/iot/latest/developerguide/job-templates.html) also needs
`jobtemplate/<id>`, and a Job whose result goes to S3 needs `iam:PassRole` on the role of its
presigned URLs (see the [actions bridge](actions-bridge.md#status-feedback-and-result)). A dashboard
that only reads robot state from shadows needs `iot:GetThingShadow` alone.

## The ROS side

The bridge is an ordinary participant in the ROS 2 graph. It adds no authentication or access
control of its own there; it uses whatever the middleware provides. Without security (the ROS 2
default), any process on the graph can publish to a topic the bridge forwards, call a service the
allowlists expose, or set the parameters of a node the bridge mirrors, with or without the cloud.

The bridge works with [SROS2](https://docs.ros.org/en/jazzy/Tutorials/Advanced/Security/Introducing-ros2-security.html)
(DDS-Security) and with the security of rmw_zenoh. Tried on Jazzy: all of the
[end-to-end tests](e2e-tests.md) pass with SROS2 on Fast DDS (default permissions), and with
rmw_zenoh 0.2.11 over mutual TLS.

### Permissions

All of the bridge's nodes run in one process, so they share one identity: one enclave, or one Zenoh
session. Its permissions have to cover:

- the bridge's own entities: publish `/aws_iot_bridge/connected`, `/rosout` and `/parameter_events`,
  subscribe `/parameter_events`, and the parameter services of each of its nodes (the hidden
  `/aws_iot_bridge/graph_watcher` node has only `get_type_description`), under the package's
  namespace (`/aws_iot_bridge` by default);
- for each allowlist entry, what the bridge does with it: subscribe or publish the topic, call the
  service, send goals to the action, use the parameter services of the node; the diagnostics
  reporter subscribes `/diagnostics`.

`ros2 security generate_policy` writes one profile per node; put the bridge's nodes in one. With DDS,
the [launch file](running.md#the-launch-file) has no argument for the enclave: the nodes it starts
use the default enclave `/`. Use `ros2 run aws_iot_bridge aws_iot_bridge --ros-args --enclave <name>`
to give the bridge its own.

### When the permissions deny something

With DDS-Security the denied entity cannot be created, and the bridge keeps running with what it can
use:

| Denied | What the bridge does |
| --- | --- |
| A topic of a topics row | The row stays inactive; a warning. |
| A service of the services allowlist | The entry is not applied; a warning. A Command for it fails with the reason (from the code; not tried). |
| An action | A Job for it fails with the reason (from the code; not tried). |
| The parameter services of a mirrored node | The node is skipped with a warning; the other nodes are unaffected. |
| The rosbag recorder's snapshot service | A warning at start; a snapshot Command fails `SNAPSHOT_FAILED` with the reason. |
| The bridge's own entities | Not tried. The bridge needs them and is expected to fail to start, with the error. |

A skipped entry is a warning, not an error: check the bridge's log after changing permissions.

### Zenoh (rmw_zenoh)

rmw_zenoh's security is Zenoh's own, in the Zenoh configuration files (mutual TLS and access
control). The `zenoh_security_tools` package of [rmw_zenoh](https://github.com/ros2/rmw_zenoh/tree/jazzy/zenoh_security_tools)
generates them from an SROS2 keystore and policy, with one configuration per process.

Zenoh creates a denied entity and drops its traffic, **silently**: a topics row becomes active
and nothing flows, and the bridge logs nothing about it. The exception is the parameters bridge,
which warns when a node does not answer a request within 10 seconds (`<node>: no answer to
<request> after 10 s`; the same warning appears for a node that is busy or gone). The services
bridge and the uploader have their own timeouts, which fail the Command (not tried under Zenoh).
