# Design decisions

Why the bridge is built the way it is, for someone who wants to change it or to judge whether it
fits. What each node does is on its own page, linked from the [README](../README.md#nodes).

## Each ROS interface maps to the AWS IoT feature with the same shape

The mapping table at the top of the [README](../README.md) has the mapping. These are the reasons
for the two that had alternatives.

**Why Commands for services, and not MQTT 5 request and response or Direct Messaging.** A service
is a request with a response, and Commands are built for that:

- **State and timeout are built in.** An execution has a status (`CREATED`, `IN_PROGRESS`,
  `SUCCEEDED`, `FAILED`, `TIMED_OUT`, ...), a timeout, and a result or a failure reason, set by AWS
  IoT and by the bridge. Nothing has to be built to track a call.
- **History is kept and auditable.** Every execution is recorded, and can be
  [listed and inspected](https://docs.aws.amazon.com/iot/latest/developerguide/iot-remote-command-execution-start-monitor.html#iot-remote-command-execution-list)
  afterwards: who asked what of which robot, when, and what came back.
- **Payloads are dynamic.** A [Command](https://docs.aws.amazon.com/iot/latest/developerguide/iot-remote-command-create-manage.html#iot-remote-command-create)
  is a payload template with parameters filled in when it is run, so one ROS service can have one
  Command whose parameters make up the request, or several Commands with different fixed requests.
  The payload carries the request as JSON, whatever the service's type.

MQTT 5 request and response is only a convention (a response topic and correlation data), with no
timeout, status, history or delivery guarantee. [Direct Messaging](https://docs.aws.amazon.com/iot/latest/developerguide/direct-messaging.html)
has lower latency, but it is an HTTP call whose confirmation waits at most 15 seconds, it needs a
caller connected over MQTT to receive a response, and it does not fit long-running work. Its
one-way, low-latency case is already served: a direct message to a topic a `to_ros_topic` row
matches ([Direct Messaging](topics-bridge.md#direct-messaging)). Request and response also belongs
in the services bridge, not the topics bridge: a ROS service call pairs a request and a response,
and a ROS topic has no reply field. Under Greengrass nucleus lite 2.7.0, components can neither
receive nor set MQTT 5 properties (response topic, correlation data, user properties), so a design
that depends on them would not work there.

**Why Jobs for actions, and not Commands.** An action is a long-running goal with feedback and
cancel, and a Job fits it:

- **One document, many robots.** A Job can target a thing group, so one document dispatches the same
  mission to every robot in it, with [rollout and abort settings](https://docs.aws.amazon.com/iot/latest/developerguide/jobs-configurations.html).
- **Per-robot status, kept and auditable.** Each robot has its own execution, with a status and the
  bridge's feedback and result in its status details. The history of a robot's executions can be
  [listed](https://docs.aws.amazon.com/iot/latest/apireference/API_ListJobExecutionsForThing.html)
  afterwards, and the Job document is versioned.
- **Cancel.** A Job, or one robot's execution of it, can be cancelled from the cloud, and the bridge
  cancels the goal.

A Command is one request to one robot with a timeout, which suits a service call and not a mission.

## One process, one connection

All the nodes run in one process and share one MQTT connection, so a robot is one MQTT client. Two
connections would use the same client ID, and AWS IoT would keep dropping one of them. The transport
is therefore a library that the `ConnectionNode` owns, not a node of its own: a node publishing
through another node would need inter-process communication for every message. The other nodes take
the connection from the process's `ConnectionRegistry`, and fail on construction with a clear error
if the connection node was not created first.

The nodes stay registered ROS components, so you can load them into a container of your own. The
bundled executable and launch file create the nodes themselves instead of loading them into a
container, because loading a component is a service call, and a lost reply to one leaves the bridge
connected with only the connection node; see [Running](running.md#the-launch-file).

**Commands are routed per process.** A Command's request topic does not say which Command it is, so
every node that handles Commands would see every execution. One router per connection subscribes
once and hands each execution to exactly one node, by the payload's `ros_service`: the ROS bag
uploader claims its own operations, and the services bridge takes the rest. An execution nobody
handles fails with `NOT_ALLOWLISTED`.

**The bridge is the only agent for the robot's AWS IoT Jobs and Commands.** A Job whose document has
no `ros_action`, and a Command no node of the bridge handles, are failed by the bridge. Another agent on the same
thing would have its work failed, so run one on a different thing. (Greengrass deployments use their
own Jobs namespace and are not affected.)

## The cloud cannot widen what the robot exposes

What the bridge exposes is the [allowlists file](allowlists.md) on the robot, read when the bridge
starts. Nothing in the cloud can change it: not a shadow, a Command or a Job. Changing what a robot
bridges is a redeployment of the file. The file is the boundary because anything that could update a
configuration shadow, or a Job, could otherwise widen the robot's allowlists with it.

**The bridge never exposes itself.** A service, a parameter node or a topic in the `/aws_iot_bridge`
namespace is refused by the allowlists (for topics, a `to_ros_topic` there), and so is a relative
name that would resolve there.
If the cloud could deactivate or shut down the bridge, nothing would be left to receive the Command
that brings it back. The bridge's own parameters are read-only.

**The ROS graph is trusted unless you secure it.** ROS 2 has no authentication or access control by
default, and the bridge adds none on the robot side. The cloud-side boundary is the allowlists, the
device certificate and the IoT policy; the robot-side boundary is the middleware's security, if you
configure it. See [Security](security.md).

## The nodes are plain nodes, not lifecycle nodes

Start-up order is the executable creating the connection node first. An allowlist is read from its
file before a bridge subscribes to anything, so nothing waits on an activation step. A
`lifecycle_manager` drives transitions with service calls, the kind of call whose lost reply stalls
start-up. A new allowlist needs a restart either way, and a failed start ends the process for its
supervisor to restart. Lifecycle nodes would split each node's set-up across the lifecycle
callbacks and make a node that waits for activation a compatibility concern. If an integrator needs to
manage the bridge with a `lifecycle_manager`, this is the decision to reopen.

## Large payloads go to S3 through a presigned URL

A service response, an action result or a ROS bag too large for AWS IoT is uploaded with one HTTP
PUT to a presigned S3 URL that the caller creates and puts in the Command payload or Job document.
The robot never holds S3 credentials, and the bridge needs no credential provider. The cost is
that a single PUT is limited to 5 GB, and multipart uploads, which need credentials, are not
supported.

## Not in scope

- **Software updates.** The bridge connects ROS 2 to AWS IoT; updating the robot's software is a
  separate concern, which AWS IoT Greengrass and other deployment tools already handle.
- **A local MQTT broker or Stream Manager.** Greengrass nucleus lite does not have them.
- **Streaming video or lidar.** That is a data plane, not the control and telemetry the bridge
  carries. Video belongs in [Amazon Kinesis Video Streams](https://aws.amazon.com/kinesis/video-streams/).
  A throttled `LaserScan` goes through the topics bridge, and a full point cloud goes into a ROS bag
  snapshot.
- **Fleet orchestration** (for example VDA 5050). It would be an application layer built on these
  bridges.
- **Uploads over 5 GB, and uploads that use the robot's own AWS credentials.**
- **A public C++ API.** See [Compatibility](compatibility.md#no-c-api).
