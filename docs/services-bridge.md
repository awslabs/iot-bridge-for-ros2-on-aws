# Services bridge: ROS 2 services ↔ AWS IoT Commands

Node `/aws_iot_bridge/services_bridge` (component `aws_iot_bridge::ServicesBridgeNode`).

Calls ROS 2 services from [AWS IoT Commands](https://docs.aws.amazon.com/iot/latest/developerguide/iot-remote-command.html).
A service is a request and a response; a Command is the same addressed to one device, with a
timeout, an execution status and a history ([concepts and status](https://docs.aws.amazon.com/iot/latest/developerguide/iot-remote-command-concepts.html)).
The timeout keeps a service call time-bound, including when the robot is offline: AWS IoT drops a
Command request whose execution has timed out, so a service is never called late (standalone, a
request sent while the robot is offline reaches it on reconnect only within the timeout; under
Greengrass nucleus lite it is lost).

What it may call is its allowlist: the `services` section of the [allowlists file](allowlists.md),
read when the bridge starts. Nothing is callable that the allowlist does not list.

A typical exchange:

```mermaid
sequenceDiagram
    autonumber
    participant Op as Operator or<br/>application
    participant Cmd as AWS IoT Commands
    participant SB as Services<br/>Bridge Node
    participant Srv as ROS 2<br/>service server

    Op->>Cmd: StartCommandExecution<br/>(payload names ros_service)
    Cmd-->>SB: Request
    SB->>Srv: Call service (allowlisted)
    Srv-->>SB: Response
    SB-->>Cmd: SUCCEEDED, result = response
    Op->>Cmd: GetCommandExecution<br/>(or Commands events)
    Cmd-->>Op: SUCCEEDED, result: response JSON
```

## Command payloads

A Command's payload names the service (`ros_service`) and carries its request (`request`, passed
through to the ROS request, with the [strict conversion](topics-bridge.md#json-to-ros-messages) of
every message from the cloud; leave it out for an empty one). The response comes back as the
execution result:

```json
{"ros_service": "/lifecycle_manager_navigation/manage_nodes", "request": {"command": 1}}
```

The bridge never sees the Command's own name, so one service can have one Command whose parameters
fill in the request (the demo's `manage-navigation-nodes`, whose `command` parameter may be 1 or 2),
or several Commands with different fixed requests.

## Allowlist

```json
{
  "allowlist": [
    {
      "ros_service": "/global_costmap/clear_entirely_global_costmap",
      "ros_type": "nav2_msgs/srv/ClearEntireCostmap"
    },
    {
      "ros_service": "/lifecycle_manager_navigation/manage_nodes",
      "ros_type": "nav2_msgs/srv/ManageLifecycleNodes",
      "timeout_sec": 15
    },
    {
      "ros_service": "/rosbag2_recorder/snapshot",
      "ros_type": "rosbag2_interfaces/srv/Snapshot"
    }
  ]
}
```

An entry names one service, by its absolute name: a per-node service such as a recorder's
`snapshot` is listed for each node it may be called on. `timeout_sec` (default 10) is how long the
service may take to appear, and then to answer. The bridge keeps a client for each listed service
from when the bridge starts, and sends a request only once the service has been available for a
second: a client created just before a call, or a service that has only just appeared, can
otherwise lose the request.

Give each Command execution a timeout (`executionTimeoutSeconds` when you start it) a little longer
than the service's `timeout_sec`: a couple of seconds is usually enough. Without one, AWS uses 10
seconds. With a shorter one, AWS marks the execution `TIMED_OUT` (`$NO_RESPONSE_FROM_DEVICE`) while
the call is still running. A `TIMED_OUT` set by AWS is not final
([command execution timeout](https://docs.aws.amazon.com/iot/latest/developerguide/iot-remote-command-concepts.html)):
the bridge's answer, when it comes, replaces it with `SUCCEEDED` or with the bridge's own failure
(`SERVICE_UNAVAILABLE`, `TIMEOUT`, ...), but whoever watches the execution may have given up on it by
then. (A Command request that reaches the robot after its timeout is another matter: AWS IoT drops
it, so it never runs late.)

## Results and failures

An execution fails with `NOT_ALLOWLISTED` if its service is not allowlisted, with
`MISSING_ROS_SERVICE` if its payload names none, and with `BAD_PAYLOAD` if its request does not fit
the service's type. `BRIDGE_ERROR` is the bridge's own failure to run the call (an exception while
preparing or sending the request, or converting the response); the reason says what happened. A response with a top-level boolean `success` that is `false` (as in
`std_srvs/srv/Trigger`, `SetBool` and many others) fails the execution with
`SERVICE_REPORTED_FAILURE`: the reason is the response's `message`, if it has one, and the result is
the response, as for a success.

A service's response is returned as the execution's result, as JSON in `result.response.S`. AWS IoT
Commands accepts at most 32,768 bytes there, so a larger response fails the execution with
`RESPONSE_TOO_LARGE`. To get one, add a presigned S3 PUT URL
([uploading with presigned URLs](https://docs.aws.amazon.com/AmazonS3/latest/userguide/PresignedUrlUploadObject.html))
to the Command payload as `response_s3_presigned_url` (next to `ros_service`): the response is
uploaded there, and the result is `{"uploaded": true, "bytes": N}`.

A Command can never call a service in the bridge's own namespace (`/aws_iot_bridge/...`, where the
bridge's nodes have their parameter services), nor one with a relative name, which would resolve
into it. Otherwise the cloud could reach the bridge's own interfaces, and if you load its nodes into
a container of your own in that namespace, unload them through the container's `unload_node`, with
nothing left to restore them. An allowlist entry like that is skipped with a warning.

## Creating the IoT Commands

The bridge needs no particular Commands: any Command whose payload names an allowlisted service
(`ros_service`) works, whatever the Command is called
([create and manage commands](https://docs.aws.amazon.com/iot/latest/developerguide/iot-remote-command-create-manage.html)).
A Command with a fixed request has a static payload; one whose request varies per execution is a
dynamic Command: a payload template whose placeholders each execution fills in. A placeholder that
is a whole JSON string value is replaced by the parameter's value with its type (a BOOLEAN becomes a
JSON boolean, an INTEGER a number), at any depth; one inside a longer string gives a string. AWS can
also restrict a parameter's values (`valueConditions`), so a Command can allow only some of a
service's requests.

`demo/cloud-stack.yaml` is a worked example (CloudFormation): it starts with Commands for the
[ROS bag uploader](rosbag-uploader.md)'s three operations, then has one per service of the demo's
services allowlist, in the same order, each displayed in the console under the name of the ROS
service it calls. Copy what you need. Its uploader Commands name the uploader by its default name,
`/aws_iot_bridge/rosbag_uploader`; a bridge launched in another namespace needs Commands that name
its uploader there.

| Demo Command (`ros2-bridge-demo-...`) | Parameters |
|---|---|
| `rosbag-snapshot-and-upload` | `s3_presigned_url`; `delete_after_upload` (default false), `recorder_node` (default `/rosbag2_recorder`) |
| `rosbag-list` | `max_bags` (default 100) |
| `rosbag-upload` | `s3_presigned_url`, `bag_path`; `delete_after_upload` (default false) |
| `manage-navigation-nodes` | `command`: 1 (PAUSE) or 2 (RESUME); AWS refuses any other value |
| `clear-around-local-costmap` | `reset_distance` (default 1.0): 0.5 to 5.0; AWS refuses any other value |
| `get-map` | `response_s3_presigned_url` |

The others are static. For example:

```
aws iot-jobs-data start-command-execution \
  --endpoint https://$(aws iot describe-endpoint --endpoint-type iot:Jobs --query endpointAddress --output text) \
  --command-arn arn:aws:iot:<region>:<account>:command/ros2-bridge-demo-rosbag-snapshot-and-upload \
  --target-arn arn:aws:iot:<region>:<account>:thing/<thing> \
  --parameters 's3_presigned_url={S=<presigned PUT URL>}'
```

The AWS CLI cannot make a presigned PUT URL (`aws s3 presign` makes GET URLs only); boto3 can. Ask
for SigV4: without it, boto3 may sign with SigV2, whose signature covers the `Content-Type` header
the uploader sends, and S3 then refuses the upload (HTTP 403, execution `UPLOAD_FAILED`). A URL is
valid at most as long as the credentials that signed it. Give it an expiry (`ExpiresIn`, in seconds)
just long enough to complete the upload: a URL passed as a Command parameter can be read back from
the execution (`GetCommandExecution`) by anyone allowed to, for as long as the execution is kept.

```
python3 -c "import boto3; from botocore.config import Config; print(boto3.client('s3', region_name='<region>', config=Config(signature_version='s3v4')).generate_presigned_url('put_object', Params={'Bucket': '<bucket>', 'Key': '<key>.mcap'}, ExpiresIn=900))"
```

An execution missing a parameter without a default is refused by AWS. Command IDs are unique in an
account and region. A deleted Command stays "pending deletion" for some hours, and none with the
same ID can be created until it is gone.
