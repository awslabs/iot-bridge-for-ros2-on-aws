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

"""Background processes (the bridge and its ROS peers).

Each process runs in its own session so its whole tree (e.g. `ros2 launch` and
the bridge process it spawns) can be signalled at once.
"""

import atexit
import logging
import os
import signal
# Fixed commands only, run as argument lists and never through a shell.
import subprocess  # nosec B404

_LOG = logging.getLogger(__name__)


class Processes:

    def __init__(self, log_dir):
        self._log_dir = log_dir
        self._procs = {}  # name -> Popen, in start order
        atexit.register(self.stop_all)  # never leave a bridge holding the client ID

    def log_path(self, name):
        return self._log_dir / f'{name}.log'

    def start(self, name, argv):
        with open(self.log_path(name), 'wb') as log:
            # argv is a list built from fixed commands and run paths; no shell
            # nosemgrep: dangerous-subprocess-use-audit
            self._procs[name] = subprocess.Popen(  # nosec B603
                argv, stdout=log, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL,
                start_new_session=True)
        _LOG.info('started %s (pid %d, log %s)', name, self._procs[name].pid, self.log_path(name))

    def running(self, name):
        proc = self._procs.get(name)
        return proc is not None and proc.poll() is None

    def stop(self, name, grace_sec=10):
        proc = self._procs.pop(name, None)
        if proc is None:
            return
        if proc.poll() is None:
            self._signal(proc, signal.SIGINT)
            try:
                proc.wait(grace_sec)
            except subprocess.TimeoutExpired:
                _LOG.warning('%s ignored SIGINT for %d s; killing it', name, grace_sec)
        # Kill the group even if the leader exited: children may linger.
        self._signal(proc, signal.SIGKILL)
        proc.wait()

    def stop_all(self):
        for name in reversed(list(self._procs)):
            self.stop(name)

    def kill(self, name):
        """Kill the whole tree at once (SIGKILL), as a crash would."""
        proc = self._procs.pop(name, None)
        if proc is not None:
            self._signal(proc, signal.SIGKILL)
            proc.wait()

    @staticmethod
    def _signal(proc, sig):
        try:
            os.killpg(proc.pid, sig)
        except ProcessLookupError:
            pass
