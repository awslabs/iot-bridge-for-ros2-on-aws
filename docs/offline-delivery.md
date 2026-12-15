# Offline delivery

What reaches a robot that was offline when something was sent to it, and when. Each path follows one
rule: what was sent takes effect when the robot reconnects, unless its sender gave it an end.

| Sent through | When the robot reconnects |
| --- | --- |
| A [Command](services-bridge.md) | It runs only within its execution timeout. AWS drops a request still queued after that. |
| A message to a ROS topic (a `to_ros_topic` row of the [topics bridge](topics-bridge.md)) | It is delivered if its MQTT 5 message expiry, when its publisher sets one, has not passed, and if the robot's session is still held (`session_expiry_sec`, default 3600 s; see [Connection parameters](connection.md#connection-parameters)). A QoS 0 message is not stored for a robot that is offline. `qos` of a row sets the QoS at which the bridge subscribes. |
| A [Job](actions-bridge.md) | It runs unless it has a scheduling end time with `endBehavior` `CANCEL`. |
| A [parameter shadow](parameters-bridge.md) | A desired value stays desired until it is changed, and is applied when the node is running. |

## Greengrass nucleus lite

Nucleus lite connects with a clean session each time. Messages to ROS topics and Command requests
sent while the robot is offline are not delivered at all. Jobs and parameter shadows are still
applied when it reconnects. See [AWS IoT Greengrass](greengrass.md).

## Choosing

- To make a message to a ROS topic never arrive late, publish it at QoS 0, or give its row `qos: 0`.
  Otherwise give its publisher an MQTT 5 message expiry.
- Give each Command an execution timeout, and each Job a scheduling end time with
  `endBehavior` `CANCEL`, when it should not run after a given time.
- Set `session_expiry_sec` to 0 to make the standalone connection use a clean session, as nucleus
  lite does.
