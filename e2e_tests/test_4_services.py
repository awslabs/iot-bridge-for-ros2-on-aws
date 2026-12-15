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

"""An IoT Command invokes a real ROS service (stock add_two_ints) and the
response comes back as the execution result; a command nobody handles is FAILED
(the commands router, with the services bridge as catch-all), and so is one whose
service is not running, or whose service answers success: false. The rosbag
Commands name the recorder in their payload; its services are allowlisted. Then
a timeout, and a response too large for the result sent by S3 instead."""

import json
import time

from rosbag2_interfaces.srv import IsPaused

from helpers.areas import LARGE_MESSAGE_BYTES, SLOW_SERVICE_SEC
from helpers.util import wait_until


def test_every_allowlist_entry_applied(harness):
    """The bridge applied every entry of the allowlists file's services section."""
    problems = harness.allowlist_not_applied(
        'services', 'services_bridge', r'services_bridge effective: (\d+) service\(s\)')
    assert not problems, problems


def test_command_calls_service(harness, aws):
    execution = aws.run_command('add-two-ints', 60, a=20, b=22)
    assert execution.get('status') == 'SUCCEEDED', execution
    assert (aws.command_result(execution) or {}).get('sum') == 42, execution


def test_rosbag_pause_and_resume_call_the_named_recorder(harness, aws, ros):
    # The payload names the recorder; /rosbag2_recorder/pause and /resume are allowlisted.
    for name, paused in (('rosbag-pause', True), ('rosbag-resume', False)):
        execution = aws.run_command(name, 60, recorder_node='/rosbag2_recorder')
        assert execution.get('status') == 'SUCCEEDED', execution
        answer = ros.call_service(IsPaused, '/rosbag2_recorder/is_paused')
        assert answer is not None and answer.paused is paused, f'after {name}: {answer}'


def test_rosbag_snapshot_writes_a_bag(harness, aws):
    snapshots = harness.bag_dir / 'snapshots'
    before = set(snapshots.glob('*.mcap'))
    execution = aws.run_command('rosbag-snapshot', 60, recorder_node='/rosbag2_recorder')
    assert execution.get('status') == 'SUCCEEDED', execution
    assert wait_until(lambda: set(snapshots.glob('*.mcap')) - before, 10, 0.5), \
        f'no new bag in {snapshots}'


def test_unknown_command_fails(harness, aws):
    execution = aws.run_command('not-allowlisted', 60)
    assert execution.get('status') == 'FAILED', execution
    assert execution.get('statusReason', {}).get('reasonCode') == 'NOT_ALLOWLISTED'


def test_command_for_a_service_that_is_not_running_fails(harness, aws):
    execution = aws.run_command('service-not-running', 60)
    assert execution.get('status') == 'FAILED', execution
    assert execution.get('statusReason', {}).get('reasonCode') == 'SERVICE_UNAVAILABLE'


def test_service_answering_success_false_fails_with_its_response(harness, aws):
    execution = aws.run_command('set-bool', 60, data=True)
    assert execution.get('status') == 'SUCCEEDED', execution

    execution = aws.run_command('set-bool', 60, data=False)
    assert execution.get('status') == 'FAILED', execution
    reason = execution.get('statusReason', {})
    assert reason.get('reasonCode') == 'SERVICE_REPORTED_FAILURE', execution
    assert reason.get('reasonDescription') == 'refused', execution
    assert aws.command_result(execution) == {'success': False, 'message': 'refused'}, execution


def _reason(execution):
    return execution.get('statusReason', {}).get('reasonCode')


def test_service_slower_than_its_timeout_fails(harness, aws):
    execution = aws.run_command('trigger', 60, ros_service='/e2e_slow')
    assert execution.get('status') == 'FAILED', execution
    assert _reason(execution) == 'TIMEOUT', execution
    time.sleep(SLOW_SERVICE_SEC)  # the service is busy until it has answered


def test_large_response_goes_to_s3(harness, aws):
    s3 = harness.s3_target()
    key = f'e2e/{harness.run_id}/large_response.json'
    execution = aws.run_command('trigger-to-s3', 90, ros_service='/e2e_large',
                                s3_presigned_url=aws.presign_put(*s3, key))
    assert execution.get('status') == 'SUCCEEDED', execution
    data = aws.get_object(*s3, key)
    assert data is not None, 'no S3 object'
    assert json.loads(data) == {'success': True, 'message': 'x' * LARGE_MESSAGE_BYTES}
    assert aws.command_result(execution) == {'uploaded': True, 'bytes': len(data)}, execution
