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

"""End-to-end (e2e) tests against real AWS IoT — pytest runner.

    source /opt/ros/jazzy/setup.bash && source install/setup.bash
    source .venv/bin/activate   # venv made with --system-site-packages
    python -m pytest e2e_tests [-k uploader] [--params F] [--bucket B]
                                [--observer ID] [--no-cleanup]
                                [--runtime standalone|nucleus-lite]

Use `python -m pytest`: the venv has no pytest script of its own, so a bare
`pytest` is /usr/bin/pytest, which runs the system Python without the venv's
boto3/paho-mqtt.

One bridge (all nodes in one process) serves the whole session. Each run's
files, including the JUnit results.xml, go to e2e_tests/logs/<run id>/.
"""

from pathlib import Path
import sys

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parent))  # e2e_tests/, for `helpers`

from helpers.harness import Harness, new_run_id, RUNTIMES  # noqa: E402
from helpers.settings import (DEFAULT_BUCKET, DEFAULT_OBSERVER, DEFAULT_PARAMS_FILE,  # noqa: E402
                              LOGS_DIR, REPO_ROOT)

RUN_ID = pytest.StashKey[str]()


@pytest.hookimpl(tryfirst=True)  # before the junitxml plugin reads --junitxml
def pytest_configure(config):
    config.stash[RUN_ID] = new_run_id()
    if not config.option.xmlpath and not config.option.collectonly:
        config.option.xmlpath = str(LOGS_DIR / config.stash[RUN_ID] / 'results.xml')


def pytest_addoption(parser):
    group = parser.getgroup('e2e', 'aws_iot_bridge end-to-end tests')
    group.addoption('--params', help='connection params file (default '
                    f'{DEFAULT_PARAMS_FILE.relative_to(REPO_ROOT)}, written by '
                    'e2e_tests/provision.py)')
    group.addoption('--bucket', help='S3 bucket for the uploader tests '
                    f'(default {DEFAULT_BUCKET.format(account="<account>")})')
    group.addoption('--observer', help='MQTT client ID of the cloud-side observer '
                    f'(default {DEFAULT_OBSERVER})')
    group.addoption('--runtime', choices=RUNTIMES, default='standalone',
                    help='how the bridge reaches AWS IoT: itself (standalone, the default), or '
                    'as a component of the Greengrass nucleus lite running here (nucleus-lite)')
    group.addoption('--no-cleanup', action='store_true',
                    help='leave Commands, Jobs and S3 objects behind for debugging '
                    '(shadows are always left as the run ended)')


@pytest.fixture(scope='session')
def harness(request):
    opt = request.config.getoption
    run = Harness(opt('--params'), opt('--bucket'), opt('--observer'),
                  opt('--no-cleanup'), request.config.stash[RUN_ID], opt('--runtime'))
    try:
        run.start()
        yield run
    finally:
        run.finish()


@pytest.fixture(autouse=True)
def bridge_alive(harness):
    """Every test needs the bridge process; fail fast if it died."""
    if not harness.bridge_running():
        pytest.fail(f'bridge process exited; see {harness.bridge_log}')


@pytest.fixture(scope='session')
def aws(harness):
    return harness.aws


@pytest.fixture(scope='session')
def ros(harness):
    return harness.ros
