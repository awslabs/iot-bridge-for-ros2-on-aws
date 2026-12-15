# IoT policy

A robot's certificate needs an [AWS IoT Core policy](https://docs.aws.amazon.com/iot/latest/developerguide/iot-policies.html).
The recommended one gives the bridge its own thing's [reserved topics](https://docs.aws.amazon.com/iot/latest/developerguide/reserved-topics.html)
and nothing else: connecting with its thing name as client ID, its named shadows (parameter
and diagnostics shadows), its Jobs and its Commands. The
[thing policy variable](https://docs.aws.amazon.com/iot/latest/developerguide/thing-policy-variables.html)
`${iot:Connection.Thing.ThingName}` stands for the connecting thing, so one policy serves the whole
fleet and each robot reaches only its own topics. Replace `REGION` and `ACCOUNT`:

```json
{
  "Version": "2012-10-17",
  "Statement": [
    {
      "Effect": "Allow",
      "Action": "iot:Connect",
      "Resource": "arn:aws:iot:REGION:ACCOUNT:client/${iot:Connection.Thing.ThingName}"
    },
    {
      "Effect": "Allow",
      "Action": [
        "iot:Publish",
        "iot:Receive"
      ],
      "Resource": [
        "arn:aws:iot:REGION:ACCOUNT:topic/$aws/things/${iot:Connection.Thing.ThingName}/shadow/name/*",
        "arn:aws:iot:REGION:ACCOUNT:topic/$aws/things/${iot:Connection.Thing.ThingName}/jobs/*",
        "arn:aws:iot:REGION:ACCOUNT:topic/$aws/commands/things/${iot:Connection.Thing.ThingName}/*"
      ]
    },
    {
      "Effect": "Allow",
      "Action": "iot:Publish",
      "Resource": "arn:aws:iot:REGION:ACCOUNT:topic/telemetry/${iot:Connection.Thing.ThingName}/*"
    },
    {
      "Effect": "Allow",
      "Action": "iot:Receive",
      "Resource": "arn:aws:iot:REGION:ACCOUNT:topic/cmd/${iot:Connection.Thing.ThingName}/*"
    },
    {
      "Effect": "Allow",
      "Action": "iot:Subscribe",
      "Resource": [
        "arn:aws:iot:REGION:ACCOUNT:topicfilter/$aws/things/${iot:Connection.Thing.ThingName}/shadow/name/*",
        "arn:aws:iot:REGION:ACCOUNT:topicfilter/$aws/things/${iot:Connection.Thing.ThingName}/jobs/*",
        "arn:aws:iot:REGION:ACCOUNT:topicfilter/$aws/commands/things/${iot:Connection.Thing.ThingName}/*",
        "arn:aws:iot:REGION:ACCOUNT:topicfilter/cmd/${iot:Connection.Thing.ThingName}/*"
      ]
    }
  ]
}
```

The `telemetry/...` and `cmd/...` resources are for the topics in the [topics bridge](topics-bridge.md)'s
allowlist, one prefix per direction, as in the AWS whitepaper
[Designing MQTT Topics for AWS IoT Core](https://docs.aws.amazon.com/whitepapers/latest/designing-mqtt-topics-aws-iot-core/mqtt-design-best-practices.html):
put the IoT topics of `from_ros_topic` rows under `telemetry/{thing}/...` (the robot may only
publish there), and the topic filters of `to_ros_topic` rows under `cmd/{thing}/...` (the robot may
only subscribe and receive there). Each prefix holds the thing name, so the variable covers it, and
a principal in the cloud can be allowed to command a robot (`iot:Publish` on `cmd/<thing>/*`)
separately from reading its telemetry. The policy compares a subscribed filter as a string:
`topicfilter/cmd/${iot:Connection.Thing.ThingName}/*` allows `cmd/my-robot/nav/+`, but not
`cmd/+/nav`. A robot that bridges nothing from the cloud needs no `cmd/...` statements.

Only what the policy allows works. AWS IoT refuses a subscribe or QoS 1 publish the policy denies
(reason code 0x87, not authorized), which the bridge logs as
`SUBSCRIBE <topic> REJECTED by AWS IoT: ...` or `PUBLISH <topic> REJECTED by AWS IoT: ...`; on a
denied QoS 0 publish (the default `qos` of a `from_ros_topic` row) it closes the connection instead,
so allowlist a topic only once the policy covers it. Rosbag uploads go to S3 through presigned URLs
and need nothing in the policy.

## Exclusive thing attachment

Attach the certificate to the thing as an
[**exclusive** thing](https://docs.aws.amazon.com/iot/latest/developerguide/exclusive-thing.html):

```
aws iot attach-thing-principal --thing-name my-robot \
  --principal <certificate ARN> --thing-principal-type EXCLUSIVE_THING
```

The certificate can then be attached to no other thing, so it stands for one robot only, and the
variable resolves to that thing for any client ID (for a diagnostic tool connecting with the robot's
certificate under its own client ID, allowed in `iot:Connect`); without it, the variable resolves
only when the client ID is the thing name. A certificate already attached non-exclusively must be
detached and attached again. The provisioning scripts of the [demo](demo.md) (`demo/provision.py`)
and the e2e tests (`e2e_tests/provision.py`) create the exclusive attachment; the demo's
stack (`demo/cloud-stack.yaml`) has exactly this policy.

Under Greengrass the bridge's MQTT traffic is the core device's, so the core device's certificate
needs this policy plus what Greengrass itself needs (see [Greengrass](greengrass.md#the-core-device)).
