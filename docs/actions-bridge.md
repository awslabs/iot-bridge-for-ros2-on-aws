# Actions bridge: ROS 2 actions ↔ AWS IoT Jobs

Node `/aws_iot_bridge/actions_bridge` (component `aws_iot_bridge::ActionsBridgeNode`).

Runs ROS 2 actions from [AWS IoT Jobs](https://docs.aws.amazon.com/iot/latest/developerguide/iot-jobs.html).
An action is a long-running goal with feedback, a result and cancellation; a Job is the same in the
cloud, and targets one robot, a [thing group](https://docs.aws.amazon.com/iot/latest/developerguide/thing-groups.html)
or a whole fleet, with rollout, scheduling, abort, timeout and retry settings
([job configurations](https://docs.aws.amazon.com/iot/latest/developerguide/jobs-configurations-details.html))
and a record of every run. Job executions are stateful and are queued while the robot is offline,
so a job created then runs when the robot reconnects; to stop a job starting late, give it a
scheduling end time with `endBehavior` `CANCEL`. The bridge follows the Jobs
[device workflow](https://docs.aws.amazon.com/iot/latest/developerguide/jobs-workflow-device-online.html)
over the [Jobs MQTT API](https://docs.aws.amazon.com/iot/latest/developerguide/jobs-mqtt-api.html),
one job at a time.

What it may run is its allowlist: the `actions` section of the [allowlists file](allowlists.md),
read when the bridge starts.

A typical exchange:

```mermaid
sequenceDiagram
    autonumber
    participant Op as Operator or<br/>application
    participant Jobs as AWS IoT Jobs
    participant AB as Actions<br/>Bridge Node
    participant Nav as ROS 2<br/>action server

    Op->>Jobs: CreateJob (Job document)
    Jobs-->>AB: notify-next
    AB->>Jobs: Get $next (pending execution)
    Jobs-->>AB: Pending execution,<br/>with its Job document
    AB->>Jobs: Update IN_PROGRESS
    AB->>Nav: Send goal<br/>(ros_action allowlisted)
    Nav-->>AB: Goal accepted
    AB->>Jobs: Update IN_PROGRESS,<br/>status details: state accepted

    loop While the action runs
        Nav-->>AB: Feedback
        AB->>Jobs: Status details: feedback
        Op->>Jobs: DescribeJobExecution
        Jobs-->>Op: IN_PROGRESS, current feedback
    end

    Nav-->>AB: Result
    AB->>Jobs: Update SUCCEEDED,<br/>status details: result
    Op->>Jobs: DescribeJobExecution<br/>(or Jobs events)
    Jobs-->>Op: SUCCEEDED, result
```

## Allowlist and Job documents

Only allowlisted actions can be driven by Jobs:

```json
{
  "allowlist": [
    {
      "ros_action": "/navigate_to_pose",
      "ros_type": "nav2_msgs/action/NavigateToPose"
    },
    {
      "ros_action": "/follow_waypoints",
      "ros_type": "nav2_msgs/action/FollowWaypoints"
    }
  ]
}
```

`ros_action` must be an absolute name: a relative one would resolve inside the bridge's namespace,
so it is skipped with a warning.

A Job document names the action (`ros_action`, as in the allowlist) and its goal (`goal`, passed
through to the ROS action goal, field for field, with the
[strict conversion](topics-bridge.md#json-to-ros-messages) of every message from the cloud):

```json
{
  "ros_action": "/navigate_to_pose",
  "goal": {
    "pose": {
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
  }
}
```

A field left out keeps its default; an unknown field fails the job. Orientations are quaternions
(a yaw of θ is `z = sin(θ/2)`, `w = cos(θ/2)`). Settings of the action server itself (for example
the waypoint follower's `stop_on_failure`) are ROS parameters of that node, set with the
[parameters bridge](parameters-bridge.md). `demo/job-documents/` has one document per action of the
demo, and a looping patrol (`follow_waypoints_loop.json`, with `number_of_loops`).

## Status, feedback and result

| ROS 2 action | Job execution |
| --- | --- |
| Goal accepted | `IN_PROGRESS` (already set when the bridge claims the job), status details `state: accepted` |
| Feedback (on change, at most 1 Hz) | `IN_PROGRESS`, status details updated |
| Goal succeeded | `SUCCEEDED` |
| Goal rejected by the action server | `FAILED`, status details `error: goal rejected` |
| Goal aborted, or canceled on the robot | `FAILED` (with `code`) |
| Job cancelled, deleted or timed out in the cloud | the bridge cancels the goal; AWS sets the status (`CANCELED`, `REMOVED`, `TIMED_OUT`) |

The bridge itself reports only `IN_PROGRESS`, `SUCCEEDED` and `FAILED`, never `REJECTED`: a job it
cannot run (a bad document, an action that is not allowlisted, an action server that is not
available, a goal the server rejects) is `FAILED`, with the reason in status details `error`.

The execution's status details carry `state: accepted` once the goal is accepted, then the action's
feedback and, when it ends, its result, each as a JSON string (`feedback`, `result`). AWS limits a
status detail to 1024 characters, so a longer result is cut and ends with `...[truncated]`.

For an action whose result can be large (e.g. a planned path), add `result_s3_presigned_url` next
to `goal`: the result is then uploaded there as JSON and `result` says
`{"uploaded":true,"bytes":N}`; if the upload fails, the execution fails (`code` `UPLOAD_FAILED` if
the action had succeeded, and `upload_error`). Let AWS IoT Jobs make the URL for each robot with
its upload placeholder, e.g.
`"result_s3_presigned_url": "${aws:iot:s3-presigned-url-upload:https://s3.<region>.amazonaws.com/<bucket>/results/${thingName}/${jobId}.json}"`
(the Job needs a role that IoT can assume to sign it, allowed `s3:PutObject` on the objects and
`s3:ListBucket` on the bucket, which Jobs checks when the Job is created; see [Presigned URL for
file upload](https://docs.aws.amazon.com/iot/latest/developerguide/create-manage-jobs.html#create-manage-jobs-presigned-URLs-upload)).
The URL must be valid when the action ends, so this suits short actions.

## Cancelling

Cancelling (or deleting) the Job execution in the cloud cancels the ROS goal. The bridge marks a
job `IN_PROGRESS` as soon as it claims it, and AWS cancels an `IN_PROGRESS` execution only with
force (`aws iot cancel-job-execution --force`, or `cancel-job --force`). Only the cloud sets
`CANCELED`; once AWS has ended an execution, the bridge reports nothing more for it. It takes the
next job once the action has stopped, or after 30 s if the action server ignores the cancel.

## Picking up jobs

The bridge reads its allowlist before it fetches anything, and asks for the first job when it
starts. Whenever the bridge is idle it asks for the next pending execution and claims it with
the version it saw (so a stale view is rejected instead of run twice); after every reconnect it
asks again, so jobs queued while the robot was offline are picked up.
