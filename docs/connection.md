# Connection node: the AWS IoT connection

Node `/aws_iot_bridge/connection` (component `aws_iot_bridge::ConnectionNode`).

Owns the bridge's one connection to AWS IoT; every other node of the package reaches the cloud
through it, so a robot is one MQTT client. It always runs, whichever other nodes you choose (see
[Running](running.md)).

The transport is detected at run time, so the same build runs either way:

- **Standalone**, the node connects to AWS IoT Core itself over MQTT 5, with the
  [AWS IoT Device SDK for C++ v2](https://github.com/aws/aws-iot-device-sdk-cpp-v2), as an
  [AWS IoT thing](https://docs.aws.amazon.com/iot/latest/developerguide/iot-thing-management.html)
  with an [X.509 certificate](https://docs.aws.amazon.com/iot/latest/developerguide/x509-client-certs.html),
  configured by the [connection parameters](#connection-parameters).
- **As a Greengrass component**, it uses the core device's connection to AWS IoT Core over
  [inter-process communication](https://docs.aws.amazon.com/greengrass/v2/developerguide/ipc-iot-core-mqtt.html),
  and the thing is the core device's. See [Running as a Greengrass component](greengrass.md).

## Connection parameters

Standalone, the connection settings are ROS parameters of the connection node: `iot_endpoint`,
`thing_name`, `certificate_file`, `private_key_file`, `root_ca_file` (plus optional `port`, default
8883, and `session_expiry_sec`, default 3600, the MQTT 5 persistent session's expiry; 0 for a clean
session). The thing name is also the MQTT client ID. They are read-only: they take their values from
the params file (or the command line) at start, and any later change (`ros2 param set`) is refused.
The bridge does not start without any of the five required ones, or with a `port` outside 1 to
65535 or a negative `session_expiry_sec`; it warns about any other entry in the connection node's
params (`'<name>' is not a parameter of the connection node and is ignored`), so a misspelt
optional parameter does not go unnoticed.
Under Greengrass these are ignored. The certificate needs the bridge's [IoT policy](iot-policy.md).

A params file is keyed by node. Use the `/**/aws_iot_bridge/<node>:` form so the same file works
for the launch file, a `ros2 run`, and a launch nested under your own namespace (a plain
`/aws_iot_bridge/connection:` key would not match `/robot1/aws_iot_bridge/connection`).
`/**/aws_iot_bridge/*:` applies to every node of the package.

```yaml
/**/aws_iot_bridge/connection:          # the connection
  ros__parameters:
    iot_endpoint: "xxxxxxxx-ats.iot.us-east-1.amazonaws.com"
    thing_name: "my-robot"
    certificate_file: "/path/certificate.pem.crt"
    private_key_file: "/path/private.pem.key"
    root_ca_file: "/path/AmazonRootCA1.pem"
```

### Protecting the private key

The private key is the robot's identity in AWS IoT: whoever holds it can connect as the robot,
with everything its [IoT policy](iot-policy.md) allows. The bridge reads it from a PEM file
(hardware keys through PKCS#11 are not supported yet), so protect that file:

- make it readable only by the user the bridge runs as (`chmod 600`, owned by that user), in a
  directory other users cannot read (`chmod 700`);
- keep it outside every directory listed in the uploader's [bag directories](rosbag-uploader.md#bag-directories),
  and out of version control and backups that others can read;
- give each robot its own certificate and key, attached to its thing only.

The demo's and e2e tests' provisioning scripts create the key this way. If a key may have been
exposed, deactivate its certificate in AWS IoT (`aws iot update-certificate --certificate-id <id>
--new-status INACTIVE`) and give the robot a new one.

## Connection state

The connection node publishes the connection's state, latched, on `/aws_iot_bridge/connected`
(`std_msgs/Bool`), so ROS nodes can react to the robot going offline.
