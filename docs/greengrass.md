# Running as a Greengrass component

On an [AWS IoT Greengrass](https://docs.aws.amazon.com/greengrass/v2/developerguide/what-is-iot-greengrass.html)
core device, the bridge runs as a component and uses the core device's connection to AWS IoT Core
over Greengrass IPC; the thing is the core device's. The transport is detected at run time: the same
build runs standalone or under Greengrass. Greengrass then also deploys and updates the robot's
software, the bridge and its allowlists file included.

`greengrass/` holds the component, `aws.labs.IotBridgeForRos2OnAws`: a recipe template and a
[Greengrass Development Kit](https://docs.aws.amazon.com/greengrass/v2/developerguide/greengrass-development-kit-cli.html)
(GDK) project whose build packages a [ZIP of the bridge's build](build.md#packaging-a-build-as-a-zip).

## Supported runtimes

- **Greengrass nucleus lite 2.7.0 or later.** The bridge needs two things that first shipped in
  2.7.0: the IPC operation `SubscribeToIoTCoreConnectionStatus`, which tells the bridge when the
  core device connects and disconnects, and the replacement of `{iot:thingName}` in the recipe's
  `accessControl`. Tested with 2.7.0.
- **The Greengrass nucleus: not yet.** Its source has `SubscribeToIoTCoreConnectionStatus`, but no
  release does yet (the latest, v2.18.4, does not), and the bridge's Greengrass transport depends on
  it.

## Build and publish

The component is made of a ZIP of the bridge's build, for the core device's distribution, Ubuntu
version and architecture. Install GDK, v1.6.2 by its commit:

```
pip install git+https://github.com/aws-greengrass/aws-greengrass-gdk-cli.git@a662a92947558b78365de59af9af0358dcb6d041
```

Then, on a machine with that distribution, Ubuntu version and architecture, build the bridge and
package it from this repository's `greengrass/` directory:

```
colcon build                      # RelWithDebInfo unless you choose otherwise
source install/setup.bash
cd <repository>/greengrass       # e.g. src/iot-bridge-for-ros2-on-aws/greengrass
gdk component build
gdk component publish --bucket <bucket> --region <region>
```

Or name a ZIP that [`scripts/package_zip.sh`](build.md#packaging-a-build-as-a-zip) made earlier
(no ROS needed then):

```
AWS_IOT_BRIDGE_ZIP=<path>/aws_iot_bridge-<version>-jazzy-noble-arm64.zip gdk component build
```

`gdk component build` writes, under `greengrass-build/`, the artifact (the ZIP) and the recipe, for
the ZIP's distribution and architecture (a recipe names one architecture); from a build, also the
ZIP's `-dbgsym.zip`, and a warning if the build is not optimised. The component's version, in
`gdk-config.json`, must be the ZIP's (the package's version). `gdk component publish` uploads
the artifact to the S3 bucket and creates the component version; a version cannot be published
twice. Without `--bucket`, GDK uses the bucket `<bucket>-<region>-<account>` from the `publish`
settings in `gdk-config.json`.

## The core device

- **ROS 2** of the same distribution under `/opt/ros/<distro>` (`ros-base` is enough), and the
  package's run dependencies (jsoncpp, libcurl, OpenSSL; the `rosdep install` of
  [Packaging a build as a ZIP](build.md#packaging-a-build-as-a-zip) installs them).
- **The IoT policy** of the core device's certificate: the bridge's [IoT policy](iot-policy.md)
  (the bridge's MQTT traffic is the core device's), plus what Greengrass itself needs, as in AWS's
  [minimal Greengrass policy](https://docs.aws.amazon.com/greengrass/v2/developerguide/device-auth.html):
  for nucleus lite, `iot:Publish` on `$aws/things/<thing>/greengrassv2/health/json`,
  `greengrass:ListThingGroupsForCoreDevice`, `GetComponentVersionArtifact`,
  `ResolveComponentCandidates`, `GetDeploymentConfiguration`, and `iot:AssumeRoleWithCertificate`
  on the role alias below.
- **A token exchange role and its role alias** (`iotRoleAlias` in the nucleus config): Greengrass
  downloads the artifact from S3 with the role's credentials, so the role needs `s3:GetObject` on
  the bucket ([device service role](https://docs.aws.amazon.com/greengrass/v2/developerguide/device-service-role.html)).
- **The ROS environment**: the component runs as the nucleus's component user (`posixUser`) and must
  share the robot's ROS graph, so give it the robot's `ROS_DOMAIN_ID`, `RMW_IMPLEMENTATION` and other
  ROS variables in a file (below). Tested only with the component running as the same user as the
  robot's ROS nodes.

`e2e_tests/provision.py` creates all of this for its test thing; see [End-to-end tests](e2e-tests.md).

## Deploy

Deploy the component to the core device's thing group (or the thing), with its configuration:

| Key | Default | Meaning |
|---|---|---|
| `EnvironmentFile` | none | A file on the device that sets the robot's ROS environment, such as `ROS_DOMAIN_ID=7` and `RMW_IMPLEMENTATION=rmw_cyclonedds_cpp`. The component sources it as a shell script before the bridge starts, as the component's user, with every variable it sets exported (`set -a`). So any command in it runs too: keep it writable only by root or the robot's administrator. |
| `AllowlistsFile` | none | The [allowlists file](allowlists.md) on the device (for example deployed with the robot's software, or with Greengrass: see [Deploying the allowlists file](#deploying-the-allowlists-file)). Without it the bridges start with empty allowlists. |
| `LogLevel` | `info` | The bridge's ROS log level (`debug`, `info`, `warn`, `error`). |

```
aws greengrassv2 create-deployment --target-arn <thing group ARN> --components '{
  "aws.labs.IotBridgeForRos2OnAws": {"componentVersion": "0.1.0", "configurationUpdate":
    {"merge": "{\"EnvironmentFile\": \"/etc/ros.env\", \"AllowlistsFile\": \"/etc/aws_iot_bridge_allowlists.json\"}"}}}'
```

The component runs every node of the package with the launch file. Their connection parameters are
not used (the connection is the core device's); the bridges' allowlists come from the
`AllowlistsFile`, read when the component starts, so a new file applies when the component
restarts. Its recipe's `accessControl` lets it publish and subscribe only on the core device's own
named shadows, Jobs and Commands topics, publish on `telemetry/<thing>/...` and subscribe on
`cmd/<thing>/...`, the topics the [IoT policy](iot-policy.md) allows (`{iot:thingName}` in the
recipe is the core device's thing name). A topics row whose IoT topic is elsewhere needs that topic added to the component's
`accessControl`; until then the nucleus refuses its publishes or subscription, and the bridge logs
the refusal. On the Greengrass nucleus, `{iot:thingName}` is replaced only with its
`interpolateComponentConfiguration` option set to `true` (v2.6.0 and later); without it nothing
matches, and every publish and subscription is refused. Its output goes to the journal on nucleus
lite (`journalctl -t aws.labs.IotBridgeForRos2OnAws`).

### Deploying the allowlists file

To deploy the allowlists file with Greengrass, put it in a component of its own (for example
`com.example.RobotAllowlists`, with `allowlists.json` as its artifact), deployed with the bridge:

- Its `startup` step copies the file to a fixed path, its work folder
  (`cp -f {artifacts:path}/allowlists.json {work:path}/allowlists.json`; `-f`, because the copy
  keeps the artifact's read-only mode, so the next version could not overwrite it otherwise). The
  artifact's own path holds the component's version, and nucleus lite does not resolve another
  component's recipe variables.
  Use `startup`, not `install`: nucleus lite binds a dependent to the `startup` or `run` step.
- Add it to the bridge's `greengrass/recipe.yaml` as a `HARD` dependency (`ComponentDependencies`),
  and set `AllowlistsFile` to the copy (`/var/lib/greengrass/work/com.example.RobotAllowlists/allowlists.json`
  on nucleus lite). Both components must run as the same user (the default).

A new version of the allowlists component then restarts the bridge, which reads the new file. The
allowlists don't go in the bridge's component configuration: a deployment reaches nucleus lite in
one MQTT message, which its default build limits to about 5 KB for the whole deployment.

## Differences from standalone

- **Message size:** nucleus lite's default limits allow MQTT messages of about 4.9 KB to the device
  and 7 KB from it. Larger ones need nucleus lite built with larger
  `-DIOTCORED_NETWORK_BUFFER_SIZE`, `-DGGL_COREBUS_MAX_MSG_LEN` and `-DGGL_IPC_MAX_MSG_LEN`. It has
  at most 10 QoS 1 publishes in flight.
- **Refusals are not logged:** the bridge does not see AWS IoT's answers to the publishes and
  subscriptions the nucleus makes for it, so it cannot log those the IoT policy refuses
  (`... REJECTED by AWS IoT`).
- **Sessions:** nucleus lite connects with a clean session each time, so messages sent to the robot
  while it was offline are lost; the bridge fetches its parameter shadows and Jobs again after
  every reconnect.
