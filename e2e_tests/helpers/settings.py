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

"""Connection settings, read from the same params file the bridge uses."""

from dataclasses import dataclass
from pathlib import Path
import re

import yaml

from .util import SetupError

E2E_DIR = Path(__file__).resolve().parents[1]  # e2e_tests/
REPO_ROOT = E2E_DIR.parent
# Defaults shared by provision.py (which creates these) and the tests (which use them).
# TEST_PREFIX names the thing, its IoT policy, the observer, the S3 bucket, and every
# Command and Job a run creates.
TEST_PREFIX = 'ros2-bridge-test'
DEFAULT_THING = TEST_PREFIX
CREDENTIALS_ROOT = REPO_ROOT / '.thing-credentials'  # gitignored
DEFAULT_PARAMS_FILE = CREDENTIALS_ROOT / DEFAULT_THING / 'params.yaml'
LOGS_DIR = E2E_DIR / 'logs'  # one <run id>/ per run; gitignored
# Client ID of the cloud-side observer; the thing's IoT policy must allow it to connect.
DEFAULT_OBSERVER = f'{TEST_PREFIX}-observer'
DEFAULT_BUCKET = TEST_PREFIX + '-{account}'  # S3 bucket names are global, so per account
# provision.py marks the thing (attribute) and bucket (tag) it creates with this. The tests
# delete all of a thing's shadows, so they refuse to run on a thing without the mark.
MARKER_KEY = 'created_by'
MARKER_VALUE = 'aws_iot_bridge_e2e_provision'  # allowed in a thing attribute value


def jobs_upload_role(thing):
    """The IAM role AWS IoT Jobs assumes to sign a Job document's upload URLs."""
    return f'{thing}-jobs'


_CONNECTION_KEYS = ('/**/aws_iot_bridge/connection', '/aws_iot_bridge/connection')


@dataclass(frozen=True)
class Connection:
    """The thing's connection parameters (the connection node's params)."""

    thing_name: str
    iot_endpoint: str
    certificate_file: str
    private_key_file: str
    root_ca_file: str

    @property
    def region(self):
        match = re.fullmatch(r'[^.]+-ats\.iot\.([a-z0-9-]+)\.amazonaws\.com', self.iot_endpoint)
        if not match:
            raise SetupError(f'cannot derive the region from endpoint {self.iot_endpoint}')
        return match.group(1)


def _connection_params(doc):
    for key in _CONNECTION_KEYS:
        if key in (doc or {}):
            return doc[key]
    raise SetupError('no /**/aws_iot_bridge/connection entry in the params file')


def load_connection(params_file):
    path = Path(params_file)
    if not path.is_file():
        raise SetupError(f'params file not found: {path} '
                         '(create the test resources with: python e2e_tests/provision.py)')
    params = _connection_params(yaml.safe_load(path.read_text())).get('ros__parameters', {})
    values = {}
    for field in Connection.__dataclass_fields__:
        values[field] = str(params.get(field, ''))
        if not values[field]:
            raise SetupError(f'{field} is empty in {path}')
    return Connection(**values)


def write_run_params(params_file, destination):
    """Write the params for this run: only the connection block from params_file
    (the allowlists file is passed to the launch separately)."""
    doc = yaml.safe_load(Path(params_file).read_text())
    run_params = {
        '/**/aws_iot_bridge/connection': _connection_params(doc),
    }
    Path(destination).write_text(yaml.safe_dump(run_params, default_flow_style=False))
