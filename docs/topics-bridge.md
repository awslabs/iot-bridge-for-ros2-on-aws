# Topics bridge: ROS 2 topics ↔ AWS IoT Core

Node `/aws_iot_bridge/topics_bridge` (component `aws_iot_bridge::TopicsBridgeNode`).

Bridges ROS 2 topics to and from [MQTT](https://docs.aws.amazon.com/iot/latest/developerguide/mqtt.html)
[topics](https://docs.aws.amazon.com/iot/latest/developerguide/topics.html) of
[AWS IoT Core](https://docs.aws.amazon.com/iot/latest/developerguide/what-is-aws-iot.html). A ROS
message travels as JSON, field for field, converted at run time from the message type the topic's
peers use: no generated code, no per-type configuration. Typically you relay selected telemetry
topics from the robot to the cloud, and selected control topics from the cloud to the robot.

What it bridges is its allowlist: the `topics` section of the [allowlists file](allowlists.md),
read when the bridge starts.

A typical exchange in each direction:

```mermaid
sequenceDiagram
    participant Op as Operator or<br/>application
    participant Core as AWS IoT Core<br/>(MQTT)
    participant TB as Topics<br/>Bridge Node
    participant ROS as ROS 2 nodes

    Note over Op,ROS: From ROS to AWS IoT Core
    autonumber 1
    loop Each message on /foo (throttled)
        ROS-->>TB: Message on /foo<br/>(allowlisted)
        TB->>Core: Publish JSON to<br/>telemetry/{thing}/foo
        Core-->>Op: Message on<br/>telemetry/{thing}/foo
    end

    Note over Op,ROS: From AWS IoT Core to ROS
    autonumber 1
    Op->>Core: Publish JSON to<br/>cmd/{thing}/bar
    Core-->>TB: Message on cmd/{thing}/bar<br/>(allowlisted)
    TB->>ROS: Publish to /bar
```

## Allowlist

One row per bridged ROS topic, which names the direction: `from_ros_topic` (ROS → IoT Core) with
an `iot_topic`, or `to_ros_topic` (IoT Core → ROS) with an `iot_topic_filter`:

```json
{
  "allowlist": [
    {
      "from_ros_topic": "/odom",
      "iot_topic": "telemetry/{thing}/odom",
      "qos": 1
    },
    {
      "from_ros_topic": "/battery_state",
      "iot_topic": "telemetry/{thing}/battery",
      "throttle_hz": 0.2
    },
    {
      "to_ros_topic": "/cmd_vel",
      "iot_topic_filter": "cmd/{thing}/cmd_vel"
    }
  ]
}
```

| Field | Rows | Meaning |
| --- | --- | --- |
| `from_ros_topic` + `iot_topic` | ROS → IoT Core | the ROS topic, and the IoT topic its messages are published to (no `+` or `#`) |
| `to_ros_topic` + `iot_topic_filter` | IoT Core → ROS | the ROS topic, and the MQTT topic filter whose messages are published on it (`+` and `#` allowed, e.g. `cmd/{thing}/nav/+`) |
| `qos` | both | the MQTT QoS, 0 or 1; default 0 from ROS (telemetry), 1 to ROS (commands) |
| `throttle_hz` | ROS → IoT Core | at most this many messages per second to the cloud; default 1, `0` for no limit (e.g. an event topic, whose messages a throttle would drop) |

`{thing}` in an IoT topic is replaced by the thing name. Put the topics under a prefix holding the
thing name, one per direction (`telemetry/{thing}/...` from ROS, `cmd/{thing}/...` to ROS), so that
one [IoT policy](iot-policy.md) covers the whole fleet and lets each robot only publish its
telemetry and only receive its commands.

A ROS topic has one row, so it is bridged in one direction only, and no two rows' IoT topics
overlap (equal topics, a topic another row's filter matches, or filters that overlap): an MQTT
topic never mixes two ROS topics, a cloud message never fans out to several, and the bridge never
receives its own publications. A row that breaks this is skipped with a warning (the later of the
two).

The cloud never publishes as the bridge, nor on a topic the bridge reads. A `to_ros_topic` row is
skipped with a warning if its topic is in the bridge's own namespace (`/aws_iot_bridge/...` by
default, where it publishes `connected`), is relative (it resolves into that namespace), or is
`/parameter_events` (read by the [parameters bridge](parameters-bridge.md)) or `/diagnostics` (read
by the [diagnostics reporter](diagnostics-reporter.md), which would send the cloud's messages back
to it). These topics can still be bridged from ROS.

## Message types and ROS QoS

A row has no message type in its config: it takes the type of its ROS peers, the topic's
publishers (from ROS) or subscribers (to ROS). It is active once the topic has peers that agree on
one type, and is logged then; until then it is retried whenever the ROS graph changes.

The ROS QoS is the bridge's choice, so that it works with any peer: from ROS it subscribes best
effort, which receives from reliable and best-effort publishers alike, or, when every publisher of
the topic is latched (transient local, like `/map` or `/tf_static`), reliable and transient local,
so it also gets the message published before it subscribed; to ROS it publishes reliable and
volatile, which reaches every subscriber and gives a node that starts later no old command. MQTT
delivers at the lower of the sender's and the subscription's QoS, so a message reaches the robot
at QoS 1 only if the cloud side publishes it at QoS 1 too.

A message from the cloud must match its ROS type strictly (see
[JSON to ROS messages](#json-to-ros-messages)); one that does not is dropped with a warning that
names the field.

## Direct Messaging

A `to_ros_topic` row also receives messages sent by
[Direct Messaging](https://docs.aws.amazon.com/iot/latest/developerguide/direct-messaging.html)
([`SendDirectMessage`](https://docs.aws.amazon.com/iot/latest/apireference/API_iotdata_SendDirectMessage.html))
to a topic its `iot_topic_filter` matches. That's one HTTPS call, addressed to the robot's MQTT
client ID: its thing name, standalone or under Greengrass. It's the lowest-latency way to act on
one connected robot, such as an operator's stop or speed command. The call fails at once if the
robot is not connected. With `--confirmation` it returns once the robot has acknowledged the
message:

```
aws iot-data send-direct-message --client-id my-robot --topic cmd/my-robot/cmd_vel \
  --confirmation --cli-binary-format raw-in-base64-out --payload '{"linear": {"x": 0.2}}'
```

Fields left out of the JSON keep their default values. As for any message to ROS, the thing's
policy must allow `iot:Receive` on the topic. The bridge sends no reply, and ignores MQTT 5
properties such as a response topic, which nucleus lite drops before they reach the bridge anyway.
For a result, use a service through [IoT Commands](services-bridge.md).

## Limits and errors

Messages to the cloud are throttled per row (`throttle_hz`, 1 Hz by default) because an AWS IoT
Core connection takes at most 100 publishes per second, counting both directions and the bridge's
own shadow, Job and Command traffic (publishes beyond it are discarded), and at most 512 KB per
second (more is delayed); see
[AWS IoT Core quotas](https://docs.aws.amazon.com/general/latest/gr/iot-core.html). For
high-bandwidth data, such as camera images or point clouds, use the
[ROS bag uploader](rosbag-uploader.md) instead.

A message from ROS is sent only if it encodes to at most 128 KB (131,072 bytes; see
[AWS IoT Core quotas](https://docs.aws.amazon.com/general/latest/gr/iot-core.html)): IoT Core
refuses a larger publish and, for QoS 0, also closes the connection. The bridge drops such a
message with a warning. Other publishes that IoT Core refuses (for example a topic the thing's
policy does not allow) or that could not be sent are logged by the transport as
`PUBLISH <topic> REJECTED by AWS IoT: reason code ...` or `PUBLISH <topic> did not complete: ...`.
These warnings are limited to one every 10 s.

## JSON to ROS messages

Everything that comes from the cloud and becomes a ROS message (a `to_ros_topic` message, a
Command's `request`, a Job's `goal`) is converted with the same strict rules; nothing is rounded,
truncated or guessed:

- An integer field takes only an integral JSON number within its range (`3` or `3.0`; not `1.7`,
  not `300` for a `uint8`); a bool field only a bool; a string field only a string; a float field
  any number in range.
- An array has to be an array: of exactly N elements for a fixed-size one, at most N for a
  bounded one.
- A key that is not a field of the message is refused (a typo such as `"dta"` would otherwise send
  a default message). A field that is absent keeps its default value, so partial messages and `{}`
  work.
- A conversion that fails names the field: `linear.x: expected a number, got "fast"`.
