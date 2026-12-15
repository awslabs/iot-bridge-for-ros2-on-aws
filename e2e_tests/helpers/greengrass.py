# Copyright 2026 Amazon.com, Inc. or its affiliates. All Rights Reserved.
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

"""The bridge as a Greengrass nucleus lite component (--runtime nucleus-lite).

Lite is installed on this machine (e2e_tests/greengrass/install_nucleus_lite.sh),
as the test thing. A run starts it if need be and goes through what a user does:
it builds and publishes the component of greengrass/ with GDK (gdk component
build packages the workspace's aws_iot_bridge; publish uploads it to the e2e
bucket), under a test name, and deploys it to the test thing group, with the
run's log level and a file of the harness's ROS environment variables (ros.env
in the run's directory) as its configuration. Lite then downloads it with its
token exchange service's credentials. At the end the run removes the component
from the device (a deployment without it), deletes the deployments, the
component and its artifact, and stops Lite. A standalone run stops Lite first: it
is connected as the same thing. The component's output goes to the journal, from
which bridge.log is written.
"""

import json
import logging
import os
from pathlib import Path
import shlex
import shutil
# Fixed commands only, run as argument lists and never through a shell.
import subprocess  # nosec B404
import time

import boto3

from .settings import REPO_ROOT, TEST_PREFIX
from .util import SetupError, wait_until

_LOG = logging.getLogger(__name__)

LITE_TARGET = 'greengrass-lite.target'
GREENGRASS_DIR = REPO_ROOT / 'greengrass'
PACKAGE_ZIP_SCRIPT = REPO_ROOT / 'scripts' / 'package_zip.sh'
# Published under a test name, so the cleanup can only delete the tests' own.
COMPONENT = f'{TEST_PREFIX}.IotBridgeForRos2OnAws'
UNIT = f'ggl.{COMPONENT}.service'
DEPLOYMENT_TIMEOUT_SEC = 300
# The ROS environment the component needs to share the tests' ROS graph.
_ROS_ENVIRONMENT = ('ROS_DOMAIN_ID', 'ROS_AUTOMATIC_DISCOVERY_RANGE', 'ROS_STATIC_PEERS',
                    'ROS_LOCALHOST_ONLY', 'RMW_IMPLEMENTATION', 'FASTRTPS_DEFAULT_PROFILES_FILE',
                    'FASTDDS_DEFAULT_PROFILES_FILE', 'CYCLONEDDS_URI', 'ZENOH_ROUTER_CONFIG_URI',
                    'ZENOH_SESSION_CONFIG_URI')


def greengrass_lite_running():
    """True if Greengrass nucleus lite is running on this machine."""
    if shutil.which('systemctl') is None:
        return False
    return _unit_active(LITE_TARGET)


def set_greengrass_lite_running(running):
    """Start or stop Greengrass nucleus lite.

    Without a password prompt: where polkit is installed, install_nucleus_lite.sh
    lets the user do exactly this. Raises SetupError, with the command to run
    instead, if systemd refuses.
    """
    verb = 'start' if running else 'stop'
    result = subprocess.run(['systemctl', '--no-ask-password', verb, LITE_TARGET],
                            capture_output=True, text=True, check=False)  # nosec B603 B607
    if result.returncode != 0:
        raise SetupError(
            f'cannot {verb} Greengrass nucleus lite ({result.stderr.strip()}); {verb} it '
            f'yourself: sudo systemctl {verb} {LITE_TARGET} (where polkit is installed, '
            f'sudo e2e_tests/greengrass/install_nucleus_lite.sh lets the tests do it)')
    _LOG.info('%s %s', 'started' if running else 'stopped', LITE_TARGET)


def _unit_active(unit):
    active = subprocess.run(
        ['systemctl', 'is-active', '--quiet', unit], check=False)  # nosec B603 B607
    return active.returncode == 0


class NucleusLiteBridge:

    def __init__(self, run_dir, connection, s3_target):
        """s3_target() gives the e2e bucket and its region (the artifact goes there)."""
        self._run_dir = Path(run_dir)
        self.log_path = self._run_dir / 'bridge.log'
        self._thing = connection.thing_name
        self._region = connection.region
        self._s3_target = s3_target
        session = boto3.session.Session(region_name=self._region)
        self._greengrass = session.client('greengrassv2')
        self._iot = session.client('iot')
        self._s3 = session.client('s3')
        self._component_arn = None
        self._group_arn = None
        self._since = None
        self._started_lite = False

    def preflight(self):
        if shutil.which('gdk') is None:
            raise SetupError('gdk not found: pip install -r e2e_tests/requirements.txt')
        try:
            self._group_arn = self._iot.describe_thing_group(
                thingGroupName=self._thing)['thingGroupArn']
        except self._iot.exceptions.ResourceNotFoundException as error:
            raise SetupError(f'no thing group {self._thing}: run python e2e_tests/provision.py') \
                from error
        account = boto3.session.Session().client('sts').get_caller_identity()['Account']
        self._component_arn = f'arn:aws:greengrass:{self._region}:{account}:components:{COMPONENT}'
        if not greengrass_lite_running():
            set_greengrass_lite_running(True)
        self._started_lite = True  # stopped at the end, even if it was running already
        self._remove()  # what a killed run left

    def start(self, params_file, allowlists_file, log_level):
        # The connection needs no parameters under Greengrass: params_file is not used.
        bucket, _ = self._s3_target()
        version = self._publish(bucket)
        environment_file = self._run_dir / 'ros.env'
        environment_file.write_text(''.join(
            f'{name}={shlex.quote(os.environ[name])}\n'
            for name in _ROS_ENVIRONMENT if name in os.environ))
        self._since = time.time()
        self._deploy({COMPONENT: {'componentVersion': version, 'configurationUpdate': {
            'merge': json.dumps({'EnvironmentFile': str(environment_file),
                                 'AllowlistsFile': str(allowlists_file),
                                 'LogLevel': log_level})}}})
        if not wait_until(self.running, DEPLOYMENT_TIMEOUT_SEC, 2):
            raise SetupError(f'{UNIT} did not start within {DEPLOYMENT_TIMEOUT_SEC} s of the '
                             f'deployment ({self._device_deployment()}); see: journalctl -a -t '
                             f'ggdeploymentd --since @{self._since:.0f}')
        _LOG.info('deployed %s %s: running %.0f s after the deployment', COMPONENT, version,
                  time.time() - self._since)

    def _publish(self, bucket):
        """Build and publish the component, as a user does, from a copy of greengrass/
        (and the script it runs) with the test name; returns its version."""
        staging = self._run_dir / 'component' / 'greengrass'
        staging.mkdir(parents=True)
        for name in ('gdk-config.json', 'recipe.yaml', 'build_component.sh'):
            shutil.copy2(GREENGRASS_DIR / name, staging)
        (staging.parent / 'scripts').mkdir()
        shutil.copy2(PACKAGE_ZIP_SCRIPT, staging.parent / 'scripts')
        config = json.loads((staging / 'gdk-config.json').read_text())
        (_, component), = config['component'].items()
        component['publish'] = {'bucket': bucket, 'region': self._region}
        config['component'] = {COMPONENT: component}
        (staging / 'gdk-config.json').write_text(json.dumps(config, indent=2))
        for command in (['build'], ['publish', '--bucket', bucket]):
            started = time.time()
            result = subprocess.run(['gdk', 'component', *command], cwd=staging,  # nosec B603 B607
                                    capture_output=True, text=True, check=False)
            output = (result.stdout + result.stderr).strip()
            if result.returncode != 0:
                raise SetupError(f'gdk component {command[0]} failed: {output}')
            for line in output.splitlines():
                if line.startswith(('packaged', 'warning')):
                    _LOG.info('gdk component build: %s', line)
            _LOG.info('gdk component %s: %.0f s', command[0], time.time() - started)
        return component['version']

    def _deploy(self, components):
        self._greengrass.create_deployment(
            targetArn=self._group_arn, deploymentName=f'{TEST_PREFIX}-e2e', components=components)

    def _device_deployment(self):
        """How the device's latest deployment went, for error messages."""
        deployments = self._greengrass.list_effective_deployments(
            coreDeviceThingName=self._thing).get('effectiveDeployments', [])
        if not deployments:
            return 'the device reports no deployment'
        latest = max(deployments, key=lambda d: d['modifiedTimestamp'])
        return (f"latest deployment {latest['deploymentId']}: "
                f"{latest.get('coreDeviceExecutionStatus')} {latest.get('reason', '')}").strip()

    def _remove(self):
        """Remove the component from the device, then from the cloud: the thing group's
        deployments, the component's versions and its artifacts."""
        pages = self._greengrass.get_paginator('list_deployments').paginate(
            targetArn=self._group_arn, historyFilter='ALL')
        deployments = [d for page in pages for d in page['deployments']]
        if deployments or self.running():
            started = time.time()
            self._deploy({})
            if not wait_until(lambda: not self.running(), DEPLOYMENT_TIMEOUT_SEC, 2):
                _LOG.warning('%s still running %d s after a deployment without it (%s)', UNIT,
                             DEPLOYMENT_TIMEOUT_SEC, self._device_deployment())
            _LOG.info('removed %s from the device: %.0f s', COMPONENT, time.time() - started)
            pages = self._greengrass.get_paginator('list_deployments').paginate(
                targetArn=self._group_arn, historyFilter='ALL')
            deployments = [d for page in pages for d in page['deployments']]
        for deployment in deployments:
            if deployment['deploymentStatus'] == 'ACTIVE':
                self._greengrass.cancel_deployment(deploymentId=deployment['deploymentId'])
            self._greengrass.delete_deployment(deploymentId=deployment['deploymentId'])
        pages = self._greengrass.get_paginator('list_component_versions').paginate(
            arn=self._component_arn)
        for version in [v for page in pages for v in page['componentVersions']]:
            self._greengrass.delete_component(arn=version['arn'])
        bucket, _ = self._s3_target()
        pages = self._s3.get_paginator('list_objects_v2').paginate(
            Bucket=bucket, Prefix=f'{COMPONENT}/')
        for item in [o for page in pages for o in page.get('Contents', [])]:
            self._s3.delete_object(Bucket=bucket, Key=item['Key'])

    def running(self):
        return _unit_active(UNIT)

    def stop(self):
        """Remove the component (else Lite would run it again when it next starts),
        then stop Lite."""
        try:
            if self._group_arn is not None:  # also after a failed start: it may have published
                try:
                    self._remove()
                finally:
                    self.refresh_log()
                    self._since = None
        finally:
            if self._started_lite:
                self._started_lite = False
                set_greengrass_lite_running(False)

    def refresh_log(self):
        """Write bridge.log from the component's output in the journal."""
        if self._since is None:
            return
        result = subprocess.run(  # nosec B603 B607
            ['journalctl', '--no-pager', '-o', 'cat', '-t', COMPONENT,
             '--since', f'@{self._since:.0f}'], capture_output=True, check=False)
        self.log_path.write_bytes(result.stdout)
