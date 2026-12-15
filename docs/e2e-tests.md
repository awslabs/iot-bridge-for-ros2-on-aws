# End-to-end (e2e) tests

pytest tests that run the real bridge (all nodes in one process, one MQTT
connection) against **real AWS IoT**, with stock ROS peers, and check the cloud
side with boto3. They are in `e2e_tests/`, outside the ROS package, so `colcon test` never runs
them.

A run uses one runtime (`--runtime`): `standalone` (the default), where the bridge
connects to AWS IoT itself (direct MQTT), or `nucleus-lite`, where it runs as a component of
the Greengrass nucleus lite installed on this machine and uses its connection.
Both use the same thing.

## Prerequisites

- **ROS 2 Jazzy or Lyrical**, with this package built: `source /opt/ros/jazzy/setup.bash &&
  source install/setup.bash` (Jazzy shown).
- **The ROS peers' packages** (a desktop install has them; `ros-base` does not):
  `sudo apt install ros-jazzy-demo-nodes-cpp ros-jazzy-action-tutorials-cpp
  ros-jazzy-rosbag2-storage-mcap`. The fibonacci server's action type differs
  between distributions; the tests read it from the running server. A few peers
  are small rclpy scripts (in `helpers/areas.py`): 10 Hz and 1 Hz publishers, and SetBool
  and Trigger services.
- **Python venv** with the system site-packages (rclpy needs ROS's Python deps):
  `python3 -m venv --system-site-packages .venv && source .venv/bin/activate &&
  pip install -r e2e_tests/requirements.txt`.
- **AWS credentials** (any way boto3 finds them) for the account you test in. Run the tests in a
  sandbox account, never in one with production robots or data: the provisioning script creates IAM
  roles, and the tests create and delete Jobs, Command executions and S3 objects. The credentials need
  permission for what the tests call: IoT `DescribeEndpoint`, `DescribeThing`,
  `ListJobExecutionsForThing`, `DescribeJobExecution`, `CancelJobExecution`, `GetCommand`,
  `GetCommandExecution`, `DeleteCommandExecution`, `CreateJob`,
  `DeleteJob`; IAM `PassRole` on the `<thing>-jobs` role (a Job that signs upload
  URLs); IoT jobs-data `StartCommandExecution`; IoT data
  `ListNamedShadowsForThing`, `Get/Update/DeleteThingShadow`, `Publish` and `SendDirectMessage`; S3 `HeadBucket`, `GetBucketLocation`, `PutObject`, `GetObject`,
  `DeleteObject` on the test bucket; STS `GetCallerIdentity`. The reconnect tests
  also need IoT `ListThingPrincipals`, `DescribeCertificate` and `UpdateCertificate`
  on the thing's certificate, and IoT data `DeleteConnection`: they deactivate the
  certificate and disconnect the thing, so it cannot reconnect while they change
  things in the cloud, then activate it again. A run killed in between leaves it
  inactive, and the next run stops and says how to activate it. A `nucleus-lite`
  run also needs Greengrass `CreateComponentVersion`, `DescribeComponent`,
  `ListComponentVersions`, `DeleteComponent`, `CreateDeployment`,
  `ListDeployments`, `CancelDeployment`, `DeleteDeployment` and
  `ListEffectiveDeployments`, IoT `DescribeThingGroup`, and S3 `ListBucket` on the
  test bucket (GDK's publish uses these, and the harness cleans up with them).
- **A dedicated test thing, its certificate and policy, its IoT Commands, and an S3
  bucket.** Each run
  deletes all of the thing's shadows, so the tests only run on a thing created by
  the provisioning script below (they check the mark it sets). Never point them at
  a real robot's thing.

## Provision the cloud resources

```
python e2e_tests/provision.py                  # create everything; safe to re-run
python e2e_tests/provision.py --delete         # remove what it created, except the bucket
python e2e_tests/provision.py --delete --delete-bucket   # ...and the (empty) bucket
```

It prints the `pytest` command to use. Options: `--thing` (default
`ros2-bridge-test`), `--bucket` (default `ros2-bridge-test-<account>`),
`--observer` (default `ros2-bridge-test-observer`), `--region`, `--credentials-dir`.
It needs, on top of the test permissions: IoT `CreateThing`, `DescribeThing`,
`DeleteThing`, `CreatePolicy`, `GetPolicy`, `CreatePolicyVersion`,
`DeletePolicyVersion`, `ListPolicyVersions`, `DeletePolicy`, `AttachPolicy`,
`DetachPolicy`, `ListTargetsForPolicy`, `AttachThingPrincipal`,
`DetachThingPrincipal`, `ListThingPrincipals`, `CreateKeysAndCertificate`,
`UpdateCertificate`, `DeleteCertificate`, `CreateCommand`, `DeleteCommand`,
`TagResource`, `ListTagsForResource`, `CreateRoleAlias`, `DescribeRoleAlias`,
`UpdateRoleAlias`, `DeleteRoleAlias`, `CreateThingGroup`, `DescribeThingGroup`,
`AddThingToThingGroup`, `DeleteThingGroup`; Greengrass `DeleteCoreDevice`,
`ListDeployments`, `CancelDeployment`, `DeleteDeployment`; IAM `GetRole`,
`CreateRole`, `UpdateAssumeRolePolicy`, `PutRolePolicy`, `ListRoleTags`,
`ListRolePolicies`, `DeleteRolePolicy`, `DeleteRole`, `PassRole` (for the role
alias); S3 `CreateBucket`, `PutBucketPublicAccessBlock`, `PutBucketTagging`,
`GetBucketTagging`, `DeleteBucket`.

Safety: it marks the thing it creates with an attribute and the bucket, Commands,
IAM roles, role alias and thing group with a tag, and `--delete` refuses anything
without the mark. A thing, bucket or
Command you made by hand is never modified or deleted; if the name is taken it
stops and asks for another. A deleted Command stays "pending deletion" for a while
(hours), and none with the same ID can be created until it is gone, so after
`--delete` wait before provisioning the same thing again. Certificate, key and `params.yaml` go in `.thing-credentials/<thing>/`
(gitignored); the private key is written once, because AWS cannot return it again.

### What the script creates (to do it by hand)

- A thing with the attribute `created_by=aws_iot_bridge_e2e_provision` (the mark
  the tests check), with a certificate and key attached, plus the Amazon root CA
  file.
- An IoT policy (named like the thing) attached to the certificate that allows: connect as the thing's
  name *and* as the observer client ID; publish/receive/subscribe on
  `telemetry/<thing>/e2e/*`, `cmd/<thing>/e2e/*`, `$aws/things/<thing>/shadow/name/*`,
  `$aws/things/<thing>/jobs/*` and `$aws/commands/things/<thing>/*`.
- A second IoT policy, `<thing>-greengrass`, also attached to the certificate,
  for what Greengrass nucleus lite does itself: publish on
  `$aws/things/<thing>/greengrassv2/health/json`, and the core device actions of
  AWS's minimal Greengrass policy (`greengrass:ListThingGroupsForCoreDevice` on the
  thing, `GetComponentVersionArtifact` on the account's components,
  `ResolveComponentCandidates` and `GetDeploymentConfiguration`), plus
  `iot:AssumeRoleWithCertificate` on the role alias below.
- An IAM role and an IoT role alias for it, both `<thing>-greengrass`: Lite's
  token exchange service gets the role's credentials with the certificate, to
  download the component's artifact. The role trusts
  `credentials.iot.amazonaws.com` only through that role alias in the same
  account (`aws:SourceAccount` and `aws:SourceArn`), and allows only
  `s3:GetObject` on the test bucket.
- An IAM role `<thing>-jobs`: AWS IoT Jobs assumes it to sign the upload URL
  placeholder of a Job document (the action-result-to-S3 test). It trusts
  `iot.amazonaws.com` (for this account's jobs only) and allows only
  `s3:PutObject` under the test bucket's `e2e/`, and `s3:ListBucket` on the
  bucket (Jobs checks the bucket with `HeadBucket` when the Job is created).
- A thing group named like the thing, with the thing in it: the runs deploy to it.
- `nucleus_lite_config.yaml`, the Greengrass nucleus lite config for the thing
  (see below), with the role alias.
- A params file with the thing's `thing_name`, `iot_endpoint`, `certificate_file`,
  `private_key_file` and `root_ca_file` under `/**/aws_iot_bridge/connection`.
  The tests read it from `--params F`
  (default `.thing-credentials/ros2-bridge-test/params.yaml`, where `provision.py`
  writes it for the default thing).
- The IoT Commands defined in `helpers/commands.py`, each named
  `<thing>-<name>` (e.g. `ros2-bridge-test-rosbag-upload`) and tagged `created_by=aws_iot_bridge_e2e_provision`. Those whose
  payload varies per run are dynamic Commands: a payload template whose
  placeholders each execution fills in (for example the presigned URL). A
  Command's payload cannot be changed, so after editing `helpers/commands.py`
  delete and re-create them (a new Command only needs `provision.py` run again);
  the tests check they all exist and match before running.
- An S3 bucket, default `ros2-bridge-test-<account>` (`--bucket B`), public
  access blocked. If it is missing the uploader tests fail with the commands to
  create it.

## Greengrass nucleus lite (for `--runtime nucleus-lite`)

```
sudo e2e_tests/greengrass/install_nucleus_lite.sh [.thing-credentials/<thing>]
```

installs the official Greengrass nucleus lite 2.7.0 `.deb` (Ubuntu 22.04 or 24.04,
Debian 12 or 13) with its default limits, configures it as the test thing (its
certificate and `nucleus_lite_config.yaml`, from `provision.py`), and starts it.
Safe to re-run. Components run as the user who ran `sudo`, so the bridge can read
the workspace and shares a ROS graph with the tests' peers. Installed some other
way, Lite needs the same: its config for the thing (with the role alias) and
components running as you. If you installed it before the role alias existed,
run the script again.

Lite and a standalone run use the same thing, so its connection and the bridge's
would keep closing each other: a standalone run stops Lite if it is running, and a
`nucleus-lite` run starts it and stops it at the end. For that the install script
adds a polkit rule (`/etc/polkit-1/rules.d/10-aws-iot-bridge-e2e.rules`) that
lets the user start and stop `greengrass-lite.target` without a password, and
nothing else. polkit is systemd's authorisation service: it decides whether a user
other than root may ask systemd to start or stop a unit. Without polkit the rule
is not written, and a run that needs Lite started or stopped stops with the
`sudo systemctl start|stop greengrass-lite.target` to run. Lite's logs:
`journalctl -a -t iotcored` (or `-t ggipcd`, `-t ggdeploymentd`, `-t tesd`, ...).

Lite needs Linux with systemd: its components are systemd units, and it
identifies an IPC client by its unit. On a Mac, run the tests in a Linux VM (for
example Ubuntu 24.04 in Multipass, Lima or UTM).

A `nucleus-lite` run deploys the bridge as a user would, through the cloud. From a
copy of `greengrass/` in the run's directory, renamed to
`ros2-bridge-test.IotBridgeForRos2OnAws` so that the cleanup cannot touch a real
component, it runs `gdk component build` (in the venv from `requirements.txt`: it
packages the workspace's installed `aws_iot_bridge`, so build that first; the
default build type, RelWithDebInfo, is right) and `gdk component publish` to the
test bucket. It then deploys that version to the thing group with its
configuration: `LogLevel` (`debug`) and `EnvironmentFile` (the harness's ROS
variables, written to the run's `ros.env`). Lite downloads the artifact with
the role alias's credentials. At the end it removes the component from the device
(a deployment without it), then deletes the group's deployments, the component
and its S3 objects; a run that starts after a killed one does the same first. The
version is the one in `gdk-config.json`, reused by every run. The component's
output goes to the journal (`journalctl -t ros2-bridge-test.IotBridgeForRos2OnAws`),
from which `bridge.log` is written. Two tests are skipped: the bridge cannot see
the acknowledgements of the publishes and subscriptions Lite sends for it, so it
cannot log their refusal. For the same reason the to-ROS qos test checks the
subscription's qos in the log only when standalone.

## Run

```
source /opt/ros/jazzy/setup.bash && source install/setup.bash && source .venv/bin/activate
python -m pytest e2e_tests [-k uploader] [--params F] [--bucket B] [--no-cleanup]
                           [--runtime standalone|nucleus-lite]
```

Use `python -m pytest`: the venv has no `pytest` script, so a bare `pytest` is the
system one, without the venv's boto3 and paho. Add `--log-cli-level=INFO` to watch
progress. A full run takes about 5 minutes, a `nucleus-lite` one about 6 (the
build, publish, deployment and removal take about a minute). Under `nucleus-lite`
the persistent-session tests are skipped: Lite owns the MQTT session.

## What a run does to your account

Before starting, it refuses to run if the credentials are for a different account
than the thing's endpoint, the thing was not created by `provision.py`, its
certificate is not active, or `aws_iot_bridge` nodes are already running (they
would share the MQTT client ID).

It then wipes the thing: **every shadow is deleted** (named and classic) and any
queued or in-progress job execution is force-cancelled. It writes this run's
allowlists file (`allowlists.json` in the run's log directory) and starts the
bridge with it; the tests use the file's entries, and the bridge's log shows that it
applied every one. At the end the shadows (the parameter and diagnostics shadows the
bridge creates) are left as the run ended, so you can inspect them; the next run
deletes them again.

It runs the provisioned Commands, passing this run's values (presigned URLs, bag
paths) as execution parameters, and creates Jobs (named
`ros2-bridge-test-<test>-<run id>`) and S3 objects (under `e2e/<run id>/`). At the
end it deletes the Command executions, Jobs and S3 objects; an execution the
bridge never answered is first reported FAILED as the thing, since AWS deletes
only finished ones. If a run is killed hard, check the last lines of its
`harness.log` for anything it could not remove. `--no-cleanup` leaves the
executions, Jobs and S3 objects in place for debugging.

## Output

Each run writes `e2e_tests/logs/<run id>/` (gitignored): `harness.log` (the
harness's own log), `bridge.log` (the bridge's stdout/stderr, at debug level),
`peer_*.log` (the ROS peers), `results.xml` (JUnit), plus `params.yaml`,
`allowlists.json` and `bags/`, the uploader's bag directory (the recorder's `snapshots/` and the
uploader tests' probe bags).
