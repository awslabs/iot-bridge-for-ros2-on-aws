# Building

Build the bridge from source in a colcon workspace; a ZIP of the build can then run on other
machines with the same distribution and architecture.

## Building from source

The repository holds two packages, `aws_iot_bridge` and the SDK vendor package
`aws_iot_device_sdk_cpp_v2_vendor`. Clone it into the `src/` directory of a colcon workspace (or
build from the repository root), then from the workspace root (Jazzy shown):

```
source /opt/ros/jazzy/setup.bash
rosdep install --from-paths src --ignore-src -y   # or --from-paths . from the repository root
colcon build        # builds the SDK vendor package first, then aws_iot_bridge
colcon test         # unit tests and linters; no AWS account needed
colcon test-result --all   # each test's counts; --verbose adds the failures' messages
```

`aws_iot_bridge` builds optimised with debug information (`RelWithDebInfo`) unless you choose a
build type, e.g. `--cmake-args -DCMAKE_BUILD_TYPE=Debug`. See [Development](development.md) for
tests and coverage.

## Packaging a build as a ZIP

`scripts/package_zip.sh` packages the `aws_iot_bridge` a workspace built, for that machine's
distribution and architecture, as `aws_iot_bridge-<version>-<distro>-<ubuntu>-<arch>.zip`: its
install prefix, with the binaries stripped (their debug information is in the matching
`-dbgsym.zip`, which, unzipped over the same directory, gdb finds). It builds nothing:

```
source install/setup.bash
scripts/package_zip.sh [output directory]
```

On a robot with the same distribution, Ubuntu version and architecture, unzip it in a directory of
its own, install its run dependencies, and source it after ROS (Jazzy on arm64 shown):

```
unzip aws_iot_bridge-<version>-jazzy-noble-arm64.zip -d /opt/aws_iot_bridge
rosdep install --from-paths /opt/aws_iot_bridge/share/aws_iot_bridge --ignore-src \
  --dependency-types exec -y
source /opt/ros/jazzy/setup.bash
source /opt/aws_iot_bridge/setup_aws_iot_bridge.bash
ros2 launch aws_iot_bridge aws_iot_bridge.launch.py params_file:=<params>.yaml
```

The same ZIP is the artifact of the [Greengrass component](greengrass.md).

## The AWS IoT Device SDK

A single dependency, the [AWS IoT Device SDK for C++ v2](https://github.com/aws/aws-iot-device-sdk-cpp-v2)
([AWS IoT Device SDKs](https://docs.aws.amazon.com/iot/latest/developerguide/iot-sdks.html)),
serves both transports (its MQTT5 client for direct MQTT, its bundled Greengrass IPC for
Greengrass). It is **not** in rosdep/apt, so it is fetched and built from a pinned commit by the
`aws_iot_device_sdk_cpp_v2_vendor` package (the standard ROS `*_vendor` idiom). One
`colcon build` at the workspace root builds the SDK and then the bridge, with no manual clone.

The SDK is built against the system's OpenSSL libcrypto, as the SDK advises for a process that also
loads OpenSSL (the bridge does, through libcurl; so does Fast DDS): one copy of libcrypto in the
process, updated with the system. The SDK is installed under the vendor package's
`opt/aws_iot_device_sdk_cpp_v2_vendor/` (the layout of `ament_vendor()`), out of the shared `lib/`
and `include/`, and linked into the bridge statically with its symbols kept private (another copy of
the AWS Common Runtime in the same process keeps its own), so it is needed to build only.
