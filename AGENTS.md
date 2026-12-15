# AGENTS.md

Guidance for coding agents and contributors working in this repository. The user documentation is
in [README.md](README.md) and [docs/](docs/); the contribution process is in
[CONTRIBUTING.md](CONTRIBUTING.md). This file holds what you need to change the code without
breaking its conventions. Keep it current: change it in the same commit as a convention, command
or layout it describes.

## What this is

IoT Bridge for ROS 2 on AWS: a ROS 2 package (`aws_iot_bridge`) that connects a robot's ROS 2
graph to AWS IoT Core, with direct MQTT or as an AWS IoT Greengrass component. Its nodes bridge
topics, parameters (as Device Shadows), services (as IoT Commands), actions (as IoT Jobs), rosbag
uploads and diagnostics.

| Path | What is in it |
|---|---|
| `aws_iot_bridge/` | The ROS package: `src/`, `include/aws_iot_bridge/`, `test/`, `launch/` |
| `aws_iot_device_sdk_cpp_v2_vendor/` | Vendors the AWS IoT Device SDK for C++ v2 (pinned to a release) |
| `e2e_tests/` | pytest end-to-end tests against real AWS; not run by `colcon test` or CI |
| `demo/` | The Nav2 demo and its provisioning script |
| `greengrass/` | Greengrass component recipes and packaging |
| `docs/` | User documentation |

## Commands

```bash
source /opt/ros/<distro>/setup.bash
colcon build --packages-select aws_iot_bridge
colcon test --packages-select aws_iot_bridge     # unit tests and linters; no AWS account needed
colcon test-result --all                         # counts per test; --verbose shows failures
```

- `colcon test` exits 0 even when tests fail. Read `colcon test-result --all`.
- Run one test executable directly: `build/aws_iot_bridge/test_<name> --gtest_filter='*Name*'`
  (after sourcing `install/setup.bash`).
- Set `AMENT_CPPCHECK_ALLOW_SLOW_VERSIONS=1` when cppcheck 2.13 refuses to run.
- A change to a header rebuilds most of the package (several minutes); a change to one `.cpp` is
  quick. Run one build at a time.
- Coverage: [docs/development.md](docs/development.md) (`-DENABLE_COVERAGE=ON`).
- End-to-end tests need an AWS account and a test thing: [docs/e2e-tests.md](docs/e2e-tests.md).
  Run them with `python -m pytest e2e_tests` (the bare `pytest` script is not installed in the
  venv). Run them after changing the transports, the shadow, Jobs or Commands clients, or
  anything they depend on.

## Code style

The ROS 2 C++ style, enforced by the `ament_lint_auto` linters (`ament_uncrustify`,
`ament_cpplint`, `ament_cppcheck`, `ament_copyright`) during `colcon test`. Format with
`ament_uncrustify --reformat src include test`. `.editorconfig` covers the basics for editors.

- 2-space indent, spaces only, 100 columns, LF line endings.
- Braces: a function or class body opens on its own line; `if`, `for`, `while`, `try` open on the
  same line, and `} else {` and `} catch (...) {` are joined.
- `T * p` and `const T & r`: a space on both sides of `*` and `&`.
- `CamelCase` types; `snake_case` functions, methods and variables (free, static and private
  functions too); private data members end in `_`; constants are `kCamelCase`.
- `on_*` registers a handler (`Transport::on_connect(cb)`). A private method that handles an event
  is `handle_*`.
- Header guards are `AWS_IOT_BRIDGE__PATH__FILE_HPP_`, not `#pragma once`. Test headers use the
  file name (`MOCK_TRANSPORT_HPP_`).
- Third-party names keep their own style (jsoncpp's `isObject()`, the AWS CRT, gmock).
- Every code file (`.cpp`, `.hpp`, `.py`, `.sh`, `.cmake`) starts with the license header used in
  the existing files. Documents and data files do not.
- Use inclusive language (allowlist/denylist, primary/replica, never the older terms).

### Comments describe the code as it is now

Code, comments, docstrings and test names describe current behaviour, as if the code had been
right from the start. Ask: would this comment exist if the code had been right the first time? If
not, leave it out. Do not write ticket or backlog numbers, stage names, "previously", "the old
code", "regression", or "in earlier testing". A present-tense reason a behaviour matters is fine
("a duplicate SUBSCRIBE replaces the broker's subscription, so replies can be lost"), and so is a
current limitation ("cancellation is not implemented").

## Architecture

- **Runners** (`src/common/*_runner.cpp`: `ActionJobRunner`, `ParameterShadowRunner`,
  `DiagnosticsReporterRunner`, `RosbagUploaderRunner`, `ServiceCommandRunner`) hold the decisions
  as plain logic. They act through an `Effects` struct of `std::function`s, and take time as an
  argument or a clock. They know nothing of ROS or AWS.
- **Nodes** (`src/*_node.cpp`) wire a runner to ROS and to the transport, and own the executor
  hand-off. They stay thin.
- **Transport** (`src/transport/`, `src/adapters/`): `Transport` is the interface the nodes use.
  `MqttTransport` sits over an `MqttClient` adapter, which is `DirectMqttClient` or
  `GreengrassIpcClient`. Only the adapters touch the AWS SDK.
- **One connection per process.** `ConnectionNode` makes it and puts it in `ConnectionRegistry`;
  the other nodes take it from there. The nodes are ROS components and are also built into one
  executable (`src/main.cpp`).
- **Allowlists.** Everything the cloud can reach is in one file, `allowlists_file`, read at start.
  A cloud input never changes what is allowed, and never targets the bridge's own namespace.
- The bridge is the sole agent for the thing's IoT Jobs and Commands.

## Rules that are easy to break

- **Callbacks that publish need exception guarding.** A throw out of an rclcpp callback, a timer,
  a worker thread or a runner effect ends the process or the executor. Use `common::guarded(...)`
  as the existing nodes do.
- **Cross-thread work goes through `ExecutorQueue`.** Transport callbacks run on the SDK's thread;
  post to the queue and do the work on the executor thread. Use a `weak_ptr` to the queue in
  callbacks that may outlive the node.
- **Shadow names** come from node names by `ParameterShadowRunner::sanitize_node_name`. Check the
  naming constraints and collisions before adding or renaming a named shadow.
- A change to a name, a configuration key or a behaviour also updates `docs/` and the README.

## Security rules

These apply from the first commit of a change, not only before a review. If one conflicts with
getting something working, say so and ask; do not trade it away quietly.

- **Deny by default.** No wildcard (`*`, `#`, `+`, or an empty allowlist that means "all") in an
  IAM policy, IoT policy, Greengrass access control, allowlist or default configuration, even
  temporarily.
- **Remote file access** takes its permitted directories from local configuration (the uploader's
  `bag_directories`). Never trust a path, bucket or URL in a request without checking it against
  that configuration.
- **The bridge's own configuration and components are out of reach** of its remote operations (see
  the bridge-namespace rule in `docs/design.md`). Refuse malformed or relative names instead of
  keeping them with a warning.
- **Error replies to a remote caller** reveal no more than that caller may know; the reason for a
  refused path stays in the robot's log.
- **IAM roles, IoT policies and IPC grants** list only the actions and resources the code uses.
  Check the list when either changes. Trust policies for assumable roles carry `aws:SourceAccount`
  and `aws:SourceArn` conditions. Demo and test resources follow the same rules; where one needs
  broad access, say it is for a sandbox account only.
- **Dependencies and downloads:** use the official source, pin by commit or digest and not by a
  movable tag or branch, and verify downloaded artefacts against a recorded SHA-256.
- **Secrets:** create private keys and credentials with mode 0600 at creation (`os.open` with the
  mode, as `demo/provision.py` does), in a 0700 directory, and keep them git-ignored. Never put
  secrets, certificate or key paths, account IDs or presigned URLs in code, logs, test output,
  committed configuration or docs.

## Testing

- Add or update a unit test for every behaviour change. Tests assert behaviour (effects, published
  messages, reports), not internals.
- **No public members only for tests.** Reach internals through the public surface. Where a test
  needs to replace something, use an optional constructor argument or a `Seams` struct (the nodes
  have them), with the production behaviour as the default. Do not add setters, getters or
  global hooks.
- Check a new test by breaking the code it covers (a mutation) and seeing it fail. A test that
  passes against the broken code tests nothing.
- Use a fake clock (a `now` function argument) instead of sleeping, and
  `MockTransport` (`test/mock_transport.hpp`) instead of a real connection. Unit tests use no
  network and no AWS account.
- Do not fix a flaky test by lengthening its wait. Find what the test depends on.

## Where to read more

Read the page in `docs/` for the part you are changing before you change it. Each node has one
(`topics-bridge.md`, `parameters-bridge.md`, `services-bridge.md`, `actions-bridge.md`,
`rosbag-uploader.md`, `diagnostics-reporter.md`), and they describe the behaviour the code and
its tests must keep. The others:

- `design.md`: why the bridge is built the way it is (the ROS-to-AWS IoT mappings, one process and
  one connection, file-only allowlists, plain nodes). Read it before proposing a change to any of
  those, and update it when you change one.
- `compatibility.md`: supported distributions, what counts as a breaking change, and that there is
  no C++ API.
- `architecture.drawio` and `connection.md`: how the nodes and the connection fit together.
- `allowlists.md`, `iot-policy.md` and `security.md`: what the cloud can reach, and the security
  model.
- `greengrass.md` and `offline-delivery.md`: running as a component, and what happens to
  commands, messages and Jobs sent while the robot is offline.
- `build.md`, `development.md`, `e2e-tests.md` and `running.md`: building, testing and running.

## Documentation

- `docs/` is the user documentation; a short README links to it. Keep the README high-level and
  the detail in `docs/`.
- Sequence diagrams are Mermaid blocks inside the `docs/` pages for each node; change the diagram
  when the behaviour it shows changes.
- Public names (executables, Commands, constants, launch arguments, components) are visible to
  users. Agree a new one before adding it.

## Pull requests

- Keep a change focused on one thing; do not reformat or refactor code you are not changing.
- Do not rename or remove a public name, configuration key, Command payload or allowlist field
  without agreeing it first. Users and their cloud-side setups depend on them
  (`docs/compatibility.md` lists what counts as breaking).
- Fill in the pull request template (`.github/PULL_REQUEST_TEMPLATE.md`), and say which tests
  were run and which were not.

## Working agreements

- Make the change that was asked for. Propose refactors and extras; do not slip them in.
- Do not commit or push unless asked. Describe the change in a suggested commit message.
- Run the build and the unit tests before saying a change is done, and say what was not run
  (for example the end-to-end tests).
