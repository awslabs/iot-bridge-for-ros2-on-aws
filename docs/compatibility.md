# Compatibility and versioning

What the bridge supports, and what counts as a breaking change. The list below is what is treated
as breaking, so that such a change is made deliberately and called out in its commit and pull
request.

## Supported distributions

The aim is to support the latest two ROS 2 long-term support (LTS) distributions, plus Rolling, on
arm64 and amd64; the [README](../README.md#supported-ros-2-distributions) lists them. CI builds all
of them, so that the next distribution's breaking changes show up early; a Rolling failure does not
fail the pipeline. See [Development and testing](development.md#ci).

There is one `main` branch for all of them. A difference between distributions is handled in code
that builds on every supported distribution without version checks where it can (for example
exported CMake targets instead of `ament_target_dependencies`, and parameter types deduced from
rclcpp's own declarations). A version check (`RCLCPP_VERSION_GTE`) is the last resort; if they pile
up, that is the signal to branch.

Unit-test coverage is measured in every CI job. Branch counts depend on the compiler, so compare
coverage within one distribution and architecture only. The
[end-to-end tests](e2e-tests.md) need an AWS account and are not run by CI; they are run by hand on
each supported distribution before a release.

## What counts as breaking

A change to any of these is breaking:

- the [allowlists file](allowlists.md)'s format, and how its entries are interpreted;
- the [Command](services-bridge.md#command-payloads) and [Job](actions-bridge.md#allowlist-and-job-documents) payload formats,
  and the result and status documents, including the reason codes;
- the [`aws_iot_bridge_diagnostics`](diagnostics-reporter.md) shadow document;
- node names, ROS parameters, launch files and their arguments, and executables;
- the AWS IoT topics the bridge itself uses (the reserved shadow, Jobs and Commands topics, which
  the [IoT policy](iot-policy.md) must allow), and the ROS topics it publishes, such as
  `/aws_iot_bridge/connected`. The topics you map in the [topics bridge](topics-bridge.md) are your
  own configuration and are not part of this;
- the registered component names (for loading the nodes into a container of your own).

Anything else may change in any release. Fixes and additions that keep all of the above working are
not breaking.

## No C++ API

The bridge has no C++ API. Its headers are not installed and no CMake target is exported, so nothing
can build against the package; the shared library holds the components and the executable's code,
and its ABI is not stable. Run the bridge as its own process, or load its components by name; neither
needs headers.

## When a break is needed

When a change cannot be made compatible, `main` takes it with a major version bump. For each released
distribution that must keep working as it was released, a branch named after the distribution
(`jazzy`, `lyrical`) is made from that distribution's last release tag, and receives fixes only.
Fixes are made on `main` first and cherry-picked. Those branches are created when the first break
needs them, not before.

When a distribution goes out of support, it is dropped from CI, its branch (if it has one) is
deleted, and compatibility code that only it needed is removed.
