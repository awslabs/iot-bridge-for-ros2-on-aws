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

"""An IoT Job drives a real ROS action (stock Fibonacci server) to SUCCEEDED
with the result in statusDetails, or in S3 when the document carries an upload
URL; a job for a non-allowlisted action is FAILED;
cancelling a running job's execution stops its action, and the next job runs.
Jobs are created while the bridge is running, so this also proves notify-next
pickup."""

import json

from helpers.util import wait_until


def test_every_allowlist_entry_applied(harness):
    """The bridge applied every entry of the allowlists file's actions section."""
    problems = harness.allowlist_not_applied(
        'actions', 'actions_bridge', r'actions_bridge effective: (\d+) action\(s\)')
    assert not problems, problems


def test_job_runs_action(harness, aws):
    execution = aws.run_job(f'fib-{harness.run_id}',
                            {'ros_action': '/fibonacci', 'goal': {'order': 7}}, 120)
    assert execution.get('status') == 'SUCCEEDED', execution
    result = aws.job_detail(execution, 'result') or {}
    assert result.get('sequence') == [0, 1, 1, 2, 3, 5, 8, 13], execution


def test_job_result_uploaded_to_s3(harness, aws):
    """With result_s3_presigned_url (made by AWS IoT Jobs from its upload
    placeholder) the result goes to S3, and statusDetails says so."""
    bucket, region = harness.s3_target()
    key = f'e2e/{harness.run_id}/${{thingName}}/result.json'
    execution = aws.run_job(
        f'fib-to-s3-{harness.run_id}',
        {'ros_action': '/fibonacci', 'goal': {'order': 4},
         'result_s3_presigned_url': aws.upload_placeholder(bucket, region, key)},
        120, upload_urls=True)
    assert execution.get('status') == 'SUCCEEDED', execution
    body = aws.get_object(bucket, region, key.replace('${thingName}', aws.thing))
    assert body is not None, 'no result in S3'
    assert json.loads(body) == {'sequence': [0, 1, 1, 2, 3]}
    assert aws.job_detail(execution, 'result') == {'uploaded': True, 'bytes': len(body)}


def test_unknown_action_fails(harness, aws):
    execution = aws.run_job(f'unknown-{harness.run_id}',
                            {'ros_action': '/e2e_not_allowlisted', 'goal': {}}, 60)
    assert execution.get('status') == 'FAILED', execution
    details = execution.get('statusDetails', {}).get('detailsMap', {})
    assert details.get('error') == 'ros_action not allowlisted: /e2e_not_allowlisted', execution


def test_cancelled_job_stops_action(harness, aws):
    # The stock server takes about 1 s per step and rejects orders above 46:
    # order 40 runs for about 40 s.
    job_id = aws.create_job(f'cancel-{harness.run_id}',
                            {'ros_action': '/fibonacci', 'goal': {'order': 40}})

    def running():
        details = aws.job_execution(job_id).get('statusDetails', {}).get('detailsMap', {})
        return 'feedback' in details
    assert wait_until(running, 60, 2), 'the job never reported feedback'

    aws.cancel_job_execution(job_id)
    assert wait_until(lambda: harness.peer_log_lines('fibonacci', 'Goal canceled'), 30, 1), \
        'the action server never cancelled the goal'
    assert aws.wait_job(job_id, 30).get('status') == 'CANCELED'

    # The bridge is free again: the next job runs.
    execution = aws.run_job(f'after-cancel-{harness.run_id}',
                            {'ros_action': '/fibonacci', 'goal': {'order': 3}}, 120)
    assert execution.get('status') == 'SUCCEEDED', execution
