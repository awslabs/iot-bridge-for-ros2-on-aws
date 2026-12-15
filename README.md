# IoT Bridge for ROS 2 on AWS

A ROS 2 package that bridges ROS 2 communication primitives to
their natural [AWS IoT](https://docs.aws.amazon.com/iot/latest/developerguide/what-is-aws-iot.html)
counterparts, so that ROS 2 robots and physical AI devices can connect to AWS IoT and be
operated remotely through AWS IoT features.

Operating a fleet of ROS 2 robots from the cloud means sending robots on missions, adjusting
settings across a group of them, retrieving the data from the moments before a fault, and finding
every robot that reports a warning or an error. ROS 2 has no cloud control plane for this; AWS IoT
Core and AWS IoT Device Management provide one as managed services.

The package lets ROS 2 developers reach AWS IoT through concepts they already know (topics,
services, actions, parameters) rather than learning AWS IoT from scratch. The
feature mapping is the pedagogy.

| ROS 2 primitive | AWS IoT feature | How they match |
| --- | --- | --- |
| Topics | [AWS IoT Core](https://docs.aws.amazon.com/iot/latest/developerguide/what-is-aws-iot.html) ([MQTT](https://docs.aws.amazon.com/iot/latest/developerguide/mqtt.html)) | Publish-subscribe messaging pattern on named topics. |
| Parameters | [Device Shadows](https://docs.aws.amazon.com/iot/latest/developerguide/iot-device-shadows.html) | Storage and management of configuration and settings. |
| Services | [Commands](https://docs.aws.amazon.com/iot/latest/developerguide/iot-remote-command.html) | Request-response interaction with a timeout. |
| Actions | [Jobs](https://docs.aws.amazon.com/iot/latest/developerguide/iot-jobs.html) | Long-running goals with feedback, a result, and cancellation. |

The package also uploads ROS bag snapshots to [Amazon S3](https://docs.aws.amazon.com/AmazonS3/latest/userguide/Welcome.html)
on command, and reports the robot's `/diagnostics` to a shadow.

# Table of Contents

* [Repository Contents](#repository-contents)
* [System Design](#system-design)
  * [Nodes](#nodes)
  * [Architecture](#architecture)
  * [Supported ROS 2 Distributions](#supported-ros-2-distributions)
  * [Design Goals](#design-goals)
* [Getting Started](#getting-started)
  * [Setup Steps](#setup-steps)
  * [Quickstart Demo](#quickstart-demo)
  * [Configuration](#configuration)
* [AWS IoT Greengrass](#aws-iot-greengrass)
* [Development and Testing](#development-and-testing)
* [Security](#security)
* [Before Deploying](#before-deploying)
  * [Security Review](#security-review)
  * [Physical Safety](#physical-safety)
* [Support](#support)
* [License](#license)

# Repository Contents

| Item | Description |
| --- | --- |
| /aws_iot_bridge | The ROS 2 package: the nodes, the transport, the launch file and the unit tests. |
| /aws_iot_device_sdk_cpp_v2_vendor | ROS 2 vendor package that builds a pinned [AWS IoT Device SDK for C++ v2](https://github.com/aws/aws-iot-device-sdk-cpp-v2) (not in rosdep or apt). |
| /demo | A simulated TurtleBot 4 with Nav2, driven from the AWS IoT console. |
| /docs | Detailed documentation of this project. |
| /e2e_tests | End-to-end tests against real AWS IoT (pytest). |
| /greengrass | Resources for publishing and deploying the bridge as an AWS IoT Greengrass component. |
| /scripts | Scripts that create ZIPs of the bridge's build. |

# System Design

## Nodes

The package consists of a connection node plus up to six optional nodes. Every node runs in the
**`aws_iot_bridge` namespace**, the package's name, so it leads every node name and every log tag.

| Node | Role | Details |
| --- | --- | --- |
| `/aws_iot_bridge/connection` | Owns the AWS IoT connection; every other node reaches the cloud through it. | [Connection](docs/connection.md) |
| `/aws_iot_bridge/topics_bridge` | ROS topics bridged to AWS IoT Core MQTT topics. | [Topics bridge](docs/topics-bridge.md) |
| `/aws_iot_bridge/parameters_bridge` | ROS node parameters mirrored to IoT Shadows. | [Parameters bridge](docs/parameters-bridge.md) |
| `/aws_iot_bridge/services_bridge` | ROS services called by IoT Commands. | [Services bridge](docs/services-bridge.md) |
| `/aws_iot_bridge/actions_bridge` | ROS actions run by IoT Jobs. | [Actions bridge](docs/actions-bridge.md) |
| `/aws_iot_bridge/rosbag_uploader` | Snapshots of a rosbag2 recorder's rolling buffer uploaded to Amazon S3, on command. | [ROS bag uploader](docs/rosbag-uploader.md) |
| `/aws_iot_bridge/diagnostics_reporter` | The robot's `/diagnostics` topic, aggregated into the `aws_iot_bridge_diagnostics` shadow. | [Diagnostics reporter](docs/diagnostics-reporter.md) |

## Architecture

All nodes run in **one process** and share a **single** MQTT connection owned by the
`/aws_iot_bridge/connection` node.

![Architecture: in the AWS Cloud, AWS IoT Core with MQTT, IoT Shadows, IoT Jobs, IoT Commands, an Amazon S3 bucket and the diagnostics shadow. On the robot, the AWS IoT Bridge: one bridge transport (direct MQTT or Greengrass IPC) holds the MQTT connection to AWS IoT Core and is shared by the topics, parameters, actions and services bridges, the ROS bag uploader and the diagnostics reporter, which talk to the robot's ROS 2 application over ROS 2 DDS.](docs/architecture.drawio.png)

- **The robot's application is unchanged:** the bridge is an ordinary participant in the robot's
  ROS 2 graph; no node of the robot's application changes or links anything.
- **One process, one connection:** the `aws_iot_bridge` executable runs the connection node and the
  other nodes; they share its MQTT connection. The nodes are also composable components, for a container
  of your own.
- **Transport detected at run time:** standalone, the bridge connects to AWS IoT Core itself (direct
  MQTT, with the AWS IoT Device SDK); as an [AWS IoT Greengrass component](https://docs.aws.amazon.com/greengrass/v2/developerguide/greengrass-components.html)
  it uses the core device's connection to AWS IoT Core via [inter-process communication](https://docs.aws.amazon.com/greengrass/v2/developerguide/ipc-iot-core-mqtt.html).
- **Allowlists from a file:** one allowlists file, shipped with the robot's software, says what
  resources are bridged; the bridge reads it when it starts.
- **JSON, field for field:** ROS messages, service requests and responses, action goals, feedback
  and results travel as JSON converted at run time from the ROS type: no generated code, any
  message type.

## Supported ROS 2 Distributions

| Distribution | Ubuntu | Architectures |
|---|---|---|
| Lyrical (LTS) | 26.04 | arm64 and amd64 |
| Jazzy (LTS) | 24.04 | arm64 and amd64 |
| Rolling | 26.04 | arm64 and amd64 |

What is supported, and what counts as a breaking change: [Compatibility and versioning](docs/compatibility.md).

## Design Goals

1. **One package:** a single ROS 2 package, built and tested in CI on the supported distributions
   and architectures.
2. **ROS concepts in, AWS IoT features out:** a ROS developer configures topics, parameters,
   services and actions; the bridge maps each to its AWS IoT counterpart.
3. **Configured, not coded:** what is bridged is data (an allowlists file), not code, and works for
   any message, service or action type.
4. **Designed for fleets:** Jobs target [thing groups](https://docs.aws.amazon.com/iot/latest/developerguide/thing-groups.html)
   with rollout and abort settings, one [IoT policy](https://docs.aws.amazon.com/iot/latest/developerguide/iot-policies.html) serves every robot through
   [thing policy variables](https://docs.aws.amazon.com/iot/latest/developerguide/thing-policy-variables.html),
   and shadows make fleet state queryable with
   [fleet indexing](https://docs.aws.amazon.com/iot/latest/developerguide/iot-indexing.html).
5. **Security design:** the robot holds no AWS credentials beyond its certificate; AWS IoT Core
   [authentication](https://docs.aws.amazon.com/iot/latest/developerguide/authentication.html) and [authorization](https://docs.aws.amazon.com/iot/latest/developerguide/iot-authorization.html) govern every connection; data is [encrypted in transit](https://docs.aws.amazon.com/iot/latest/developerguide/data-protection.html); nothing is bridged that the
   allowlists file does not list; rosbag uploads go only to presigned S3 URLs and only bag files from the configured bag directories are sent.
   You remain responsible for the IoT policy, the IAM permissions of cloud principals and the
   security of the robot's ROS 2 graph.
6. **Standalone or AWS IoT Greengrass:** the same build runs with its own connection to AWS IoT Core
   or runs as an AWS IoT Greengrass component.
7. **One AWS IoT Core connection per robot:** all nodes share one MQTT connection, so a robot is one MQTT client.
8. **Robust to the network:** shadows and Jobs fetched again after every reconnect.
9. **Capture before, not after:** rosbag uploads come from a rolling snapshot buffer, so the
   seconds leading up to an incident reach S3, not just its aftermath.

Why it is built this way: [Design decisions](docs/design.md).

# Getting Started

## Setup Steps

1. **Build** the bridge from source: [Building](docs/build.md).
2. **Register the robot** as an [AWS IoT thing](https://docs.aws.amazon.com/iot/latest/developerguide/iot-thing-management.html)
   with a certificate, attached exclusively, and the bridge's [IoT policy](docs/iot-policy.md).
3. **Write a params file** with the thing's endpoint, name and certificate, and an
   **allowlists file** with what to bridge: [Connection parameters](docs/connection.md#connection-parameters),
   [Allowlists](docs/allowlists.md).
4. **Launch** the bridge:

   ```
   ros2 launch aws_iot_bridge aws_iot_bridge.launch.py params_file:=<params>.yaml \
       allowlists_file:=<allowlists>.json
   ```

   `/aws_iot_bridge/connected` turns `true` once it is connected: [Running](docs/running.md),
   [Connection](docs/connection.md#connection-state).
5. **Use it from the cloud:** the [topics](docs/topics-bridge.md),
   [parameters](docs/parameters-bridge.md), [services](docs/services-bridge.md) and
   [actions](docs/actions-bridge.md) bridges, the [ROS bag uploader](docs/rosbag-uploader.md) and the
   [diagnostics reporter](docs/diagnostics-reporter.md).

To see it all working first, run the [demo](#quickstart-demo): its provisioning script does steps 2 and 3.

## Quickstart Demo

`demo/` drives a simulated TurtleBot 4 running stock Nav2 from the AWS IoT console, with every node
of the bridge: a patrol as a Job, a goal over MQTT, the robot's odometry as MQTT telemetry, a speed
limit in a shadow, the rosbag recorder's services called by Commands, a rosbag snapshot uploaded to
S3, a staged fault in `/diagnostics`, and a patrol stopped by cancelling its Job. One script
provisions the cloud side. See [Demo](docs/demo.md).

## Configuration

Two kinds of configuration, kept deliberately separate:

- **The connection** (standalone only): ROS parameters of the connection node, in a per-device
  params file written at provisioning. See [Connection parameters](docs/connection.md#connection-parameters).
- **What is bridged:** a fleet **allowlists file**, the same on every robot and shipped with each
  deployment (keep it in version control with the rest of the robot's software). The bridge reads
  it when it starts; a new version applies when the bridge restarts. See
  [Allowlists](docs/allowlists.md).

The robot's certificate needs the bridge's [IoT policy](docs/iot-policy.md).

# AWS IoT Greengrass

AWS IoT Greengrass is optional. If you already manage your robot software with Greengrass, the
bridge fits into those deployments as the component `aws.labs.IotBridgeForRos2OnAws`. If you
don't, the standalone transport connects the robot with no extra runtime on it. See
[Running as a Greengrass component](docs/greengrass.md).

# Development and Testing

`colcon test` runs the unit tests and linters; CI runs them, with coverage, for every supported
distribution on arm64 and amd64. End-to-end tests against real AWS IoT are in `e2e_tests/`. See
[Development and testing](docs/development.md) and [End-to-end tests](docs/e2e-tests.md).

# Security

The cloud can reach only what the [allowlists file](docs/allowlists.md) on the robot exposes, and
only a new file widens it: one shipped with the robot's software, or a Greengrass deployment.
Within it, whoever may send the robot Commands, Jobs or
messages on its to-ROS topics, or update its parameter shadows, can control the robot: grant those
permissions only to the principals that operate it (see
[Who may control a robot from the cloud](docs/security.md#who-may-control-a-robot-from-the-cloud)).
The ROS 2 graph the bridge runs on is trusted unless you secure it with SROS2 or rmw_zenoh security.
See the [Security model](docs/security.md).

If you discover a potential security issue in this project, notify AWS Security via the
[vulnerability reporting page](https://aws.amazon.com/security/vulnerability-reporting/). Please do
not create a public GitHub issue.

# Before Deploying

Know that the package is provided for research, development, and evaluation purposes. You should
do an independent assessment and determine if the package meets your standards, organizational
needs, and that your use would comply with all applicable laws, rules, and regulations that apply
to you and your content.

## Security Review

Security is a shared responsibility between AWS and you, as described in the
[Shared Responsibility Model](https://aws.amazon.com/compliance/shared-responsibility-model/).
You should conduct your own security review and testing of the package and the derivatives you
derive from it before deploying.

## Physical Safety

This package is provided for research, development, and evaluation purposes. It is not safety
certified and has not been developed in accordance with any functional safety-standard.

This package has not been assessed, tested, or qualified for use in any safety-critical systems or
safety-critical paths.

Cloud operations complement, but don't replace, the safety systems on your robot. Keep on-robot
safety controls, such as emergency stops and speed limits, independent of the bridge and the
cloud, and keep them out of the allowlists file, so that nothing sent from the cloud can change
or disable them.

See [Offline delivery](docs/offline-delivery.md) for when something sent to a robot that was
offline takes effect.

# Support

Issues and pull requests are welcome. The project is not an AWS service and is not covered by AWS
Support.

# License

This project is licensed under the Apache-2.0 License. See [LICENSE](LICENSE) and [NOTICE](NOTICE).
