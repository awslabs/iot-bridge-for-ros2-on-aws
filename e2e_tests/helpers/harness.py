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

"""One end-to-end run: the real bridge (all nodes in ONE process, one MQTT
connection) against real AWS IoT, plus the ROS peers it talks to.

The runtime is standalone (the bridge connects to AWS IoT itself) or
nucleus-lite (the bridge is a Greengrass nucleus lite component, using Lite's
connection; see greengrass.py). Both use the same thing.

Lifecycle: start() (pre-flight, peers, wipe the dedicated thing, the allowlists
file, bridge, wait for connected and all nodes) ... tests ... finish() (stop processes,
delete the Commands, Jobs and S3 objects the run created; shadows are left as
they are). Each run's files (harness.log, bridge.log, peer_*.log,
the generated params.yaml and allowlists.json, bags/) go to e2e_tests/logs/<run id>/;
bags/ is the uploader's one bag directory (the recorder writes bags/snapshots/).
"""

import json
import logging
from pathlib import Path
# Test values and run ids that must not repeat; not used for security.
import random
import re
import time
import uuid

from ament_index_python.packages import get_package_prefix, PackageNotFoundError

from . import areas
from .aws import AwsIot
from .greengrass import greengrass_lite_running, NucleusLiteBridge, set_greengrass_lite_running
from .mqtt import Mqtt
from .processes import Processes
from .ros import CONNECTED_TOPIC, RosProbe
from .settings import (DEFAULT_BUCKET, DEFAULT_OBSERVER, DEFAULT_PARAMS_FILE, load_connection,
                       LOGS_DIR, write_run_params)
from .util import SetupError, wait_until

_LOG = logging.getLogger(__name__)

RUNTIMES = ('standalone', 'nucleus-lite')


def new_run_id():
    return time.strftime('%Y%m%d%H%M%S') + f'-{random.randint(0, 99999)}'  # nosec B311


class BridgeStartError(RuntimeError):
    """The bridge did not come up connected."""


class StandaloneBridge:
    """The bridge as a process of this harness."""

    def __init__(self, procs):
        self._procs = procs
        self.log_path = procs.log_path('bridge')

    def preflight(self):
        # Lite is connected as the same thing: each connection would keep closing the other.
        if greengrass_lite_running():
            set_greengrass_lite_running(False)

    def start(self, params_file, allowlists_file, log_level):
        self._procs.start('bridge', [
            'ros2', 'launch', 'aws_iot_bridge', 'aws_iot_bridge.launch.py',
            f'params_file:={params_file}', f'allowlists_file:={allowlists_file}',
            f'log_level:={log_level}'])

    def running(self):
        return self._procs.running('bridge')

    def stop(self):
        self._procs.stop('bridge')

    def refresh_log(self):
        pass  # the process writes it


class Harness:

    def __init__(self, params_file=None, bucket=None, observer_client_id=None,
                 no_cleanup=False, run_id=None, runtime='standalone'):
        self.params_file = Path(params_file or DEFAULT_PARAMS_FILE)
        self.connection = load_connection(self.params_file)
        self.run_id = run_id or new_run_id()
        self.run_dir = LOGS_DIR / self.run_id
        self.run_dir.mkdir(parents=True, exist_ok=True)
        self.allowlists_file = self.run_dir / 'allowlists.json'
        self.bag_dir = self.run_dir / 'bags'  # the uploader's bag_directories
        self.bag_dir.mkdir(exist_ok=True)
        self._log_to_file()
        self._bucket = bucket
        self._bucket_region = None
        self._no_cleanup = no_cleanup
        self.procs = Processes(self.run_dir)
        if runtime not in RUNTIMES:
            raise SetupError(f'unknown runtime {runtime}; one of {", ".join(RUNTIMES)}')
        self.runtime = runtime
        self._bridge = (NucleusLiteBridge(self.run_dir, self.connection, self.s3_target)
                        if runtime == 'nucleus-lite'
                        else StandaloneBridge(self.procs))
        self.aws = AwsIot(self.connection)
        self.mqtt = Mqtt(self.connection, observer_client_id or DEFAULT_OBSERVER)
        self.ros = None  # created in start(), after the ROS environment is checked
        _LOG.info('run %s (%s), logs in %s', self.run_id, runtime, self.run_dir)

    def _log_to_file(self):
        handler = logging.FileHandler(self.run_dir / 'harness.log')
        handler.setFormatter(logging.Formatter('%(asctime)s %(levelname)s %(name)s: %(message)s'))
        package_logger = logging.getLogger(__package__)
        package_logger.addHandler(handler)
        package_logger.setLevel(logging.INFO)

    @property
    def thing(self):
        return self.connection.thing_name

    def iot_topic(self, template):
        return template.format(thing=self.thing)

    # --- lifecycle ---------------------------------------------------------------
    def start(self):
        try:
            get_package_prefix('aws_iot_bridge')
        except PackageNotFoundError as error:
            raise SetupError('aws_iot_bridge not found: build it and source '
                             'install/setup.bash first') from error
        self.ros = RosProbe()
        self.aws.preflight()
        self._bridge.preflight()
        # nosemgrep: arbitrary-sleep -- settle time for ROS discovery
        time.sleep(3)  # discovery, so the next check can see a running bridge
        if any(n.startswith('/aws_iot_bridge/') for n in self.ros.node_names()):
            raise SetupError('aws_iot_bridge nodes are already running; stop them first '
                             '(they use the same MQTT client ID)')

        for name, (argv, node) in areas.PEERS.items():
            self._start_peer(name, argv, node)
        self._start_peer('recorder', *areas.recorder_peer(self.bag_dir / 'snapshots'))
        found = {}

        def fibonacci_seen():
            found['type'] = self.ros.action_type(areas.FIBONACCI_ACTION)
            return found['type'] is not None
        if not wait_until(fibonacci_seen, 30, 1):
            raise SetupError(f'action {areas.FIBONACCI_ACTION} not in the ROS graph; '
                             f'see {self.procs.log_path("peer_fibonacci")}')
        _LOG.info('%s is a %s', areas.FIBONACCI_ACTION, found['type'])
        areas.prepare_cloud(self.aws)

        write_run_params(self.params_file, self.run_dir / 'params.yaml')
        self.allowlists_file.write_text(
            json.dumps(areas.allowlists(found['type'], self.bag_dir), indent=2))
        # Debug logging: SUBSCRIBE/SUBACK and every received message are in bridge.log.
        self._bridge.start(self.run_dir / 'params.yaml', self.allowlists_file, 'debug')
        _LOG.info('waiting for %s = true ...', CONNECTED_TOPIC)
        if not wait_until(lambda: self.ros.connected() is True, 90, 1):
            raise BridgeStartError(f'bridge did not connect within 90 s; see {self.bridge_log}')
        # The connection node alone reports connected: wait for the other nodes too.
        _LOG.info('waiting for all %d bridge nodes ...', len(areas.BRIDGE_NODES))
        if not wait_until(lambda: not self._missing_bridge_nodes(), 60, 1):
            raise BridgeStartError(
                f'bridge nodes missing after 60 s: {sorted(self._missing_bridge_nodes())}; '
                f'see {self.bridge_log}')

    def _missing_bridge_nodes(self):
        return set(areas.BRIDGE_NODES) - self.ros.node_names()

    def _start_peer(self, name, argv, node):
        self.procs.start(f'peer_{name}', argv)
        if not wait_until(lambda: node in self.ros.node_names(), 30, 1):
            raise SetupError(f'ROS peer {name} ({node}) did not come up; '
                             f'see {self.procs.log_path("peer_" + name)}')

    def crash_and_restart_peer(self, name):
        """Kill the ROS peer `name` (no clean shutdown) and start it again."""
        self.procs.kill(f'peer_{name}')
        self._start_peer(name, *areas.PEERS[name])

    def finish(self):
        try:
            self._bridge.stop()
        finally:
            self.procs.stop_all()
        if self._no_cleanup:
            _LOG.info('no-cleanup: leaving Command executions, Jobs and S3 objects in place')
        else:
            # The bridge is stopped, so the thing's client ID is free.
            self.aws.cleanup(end_executions=lambda ids: self.mqtt.end_command_executions(
                self.connection.thing_name, ids))
        if self.ros:
            self.ros.shutdown()
            self.ros = None
        _LOG.info('run %s finished; logs in %s', self.run_id, self.run_dir)

    def bridge_running(self):
        return self._bridge.running()

    # --- operations spanning ROS and the cloud ------------------------------------
    def send_to_robot(self, ros_topic, unexpected_ros_topic=None, timeout_sec=20, via='publish',
                      iot_topic=areas.TO_ROBOT_IOT_TOPIC):
        """Send one cloud message on `iot_topic` (a template with {thing}; default the
        to_robot IoT topic): published to the broker, or as a direct message
        ('direct', or 'direct_confirmed' to wait for the PUBACK).

        Returns (arrived on ros_topic, arrived on unexpected_ros_topic).
        """
        marker = f'e2e-{self.run_id}-{uuid.uuid4().hex[:8]}'
        expected = self.ros.listen(ros_topic)
        unexpected = self.ros.listen(unexpected_ros_topic) if unexpected_ros_topic else None
        try:
            wait_until(lambda: expected.publisher_count() > 0, 10, 0.2)  # bridge pub matched
            # nosemgrep: arbitrary-sleep -- settle time after the bridge publisher matched
            time.sleep(1)
            topic, payload = self.iot_topic(iot_topic), {'data': marker}
            if via == 'publish':
                self.aws.publish(topic, payload)
            else:
                self.aws.send_direct_message(topic, payload,
                                             confirmation=via == 'direct_confirmed')
            arrived = bool(wait_until(lambda: expected.received(marker), timeout_sec, 0.2))
            stray = False
            if unexpected:
                # nosemgrep: arbitrary-sleep -- observation window for a stale route
                time.sleep(2)  # a stale route would have delivered by now
                stray = unexpected.received(marker)
            return arrived, stray
        finally:
            expected.close()
            if unexpected:
                unexpected.close()

    def s3_target(self):
        """(bucket, region) for upload tests; default DEFAULT_BUCKET for the account."""
        if self._bucket_region is None:
            self._bucket = self._bucket or DEFAULT_BUCKET.format(account=self.aws.account)
            self._bucket_region = self.aws.s3_bucket_region(self._bucket)
        return self._bucket, self._bucket_region

    # --- the bridge log --------------------------------------------------------------
    @property
    def bridge_log(self):
        return self._bridge.log_path

    def bridge_log_lines(self, pattern):
        self._bridge.refresh_log()
        return self._log_lines(self.bridge_log, pattern)

    def allowlist_not_applied(self, section, bridge, applied, timeout_sec=30):
        """How the bridge failed to apply every entry of `section` of the allowlists
        file ([] if it did): its log must have `allowlists_file <path>: <n> <section>
        entries` and the bridge's count of what it applied, `applied` (a pattern with
        one group for the number), with n the section's entries as written here, and
        no ERROR line from logger aws_iot_bridge.<bridge>."""
        entries = len(json.loads(self.allowlists_file.read_text())[section]['allowlist'])
        path = re.escape(str(self.allowlists_file))
        read = rf'allowlists_file {path}: (\d+) {section} entries'
        wait_until(lambda: self.bridge_log_lines(read) and self.bridge_log_lines(applied),
                   timeout_sec, 1)
        problems = []
        for what, pattern in (('read', read), ('applied', applied)):
            counts = [int(re.search(pattern, line).group(1))
                      for line in self.bridge_log_lines(pattern)]
            if not counts or set(counts) != {entries}:
                problems.append(f'{what}: {counts or "no line"} matching {pattern!r}, '
                                f'not {entries}')
        errors = self.bridge_log_lines(rf'\[ERROR\] \[[0-9.]+\] \[aws_iot_bridge\.{bridge}\]')
        problems += [f'ERROR line: {line[:200]}' for line in errors]
        return problems

    def peer_log_lines(self, peer, pattern):
        """Lines of ROS peer `peer`'s log (a name in areas.PEERS) matching pattern."""
        return self._log_lines(self.procs.log_path(f'peer_{peer}'), pattern)

    @staticmethod
    def _log_lines(path, pattern):
        regex = re.compile(pattern)
        text = path.read_text(errors='replace') if path.exists() else ''
        return [line for line in text.splitlines() if regex.search(line)]
