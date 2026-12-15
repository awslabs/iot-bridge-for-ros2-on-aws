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

"""Disconnect the bridge from AWS IoT, and keep it from reconnecting, by
deactivating the thing's certificate and deleting its connection; then check
/aws_iot_bridge/connected goes false -> true, a cloud->ROS message still
arrives, and a parameter set and a job created while the bridge was offline both
reach it.
The disconnect cleans the session, which deletes the bridge's session on AWS:
this proves resubscribe-everything and re-fetching shadows, NOT
persistent-session resumption.
The parameter update and the job creation happen while the certificate is
inactive, so they are certain to happen while the bridge is offline. The job's
notify-next goes to the deleted session, so only the bridge's fetch after
reconnecting can find it.
Runs after the other areas (with test_8b): it deliberately disturbs the connection."""

# Test values and run ids that must not repeat; not used for security.
import random

import pytest

from helpers.areas import (AFTER_RECONNECT_IOT_TOPIC, AFTER_RECONNECT_ROS_TOPIC,
                           PARAMETERS_TARGET_NODE, PARAMETERS_TARGET_SHADOW)
from helpers.util import wait_until

ROS_TOPIC = AFTER_RECONNECT_ROS_TOPIC
OFFLINE_VALUE = random.randint(1000, 33767)  # nosec B311
OFFLINE_JOB = {}  # job_id of the job created while the bridge is offline
OFFLINE = {}  # the status history up to the end of the offline changes


@pytest.fixture(scope='module')
def connection_mark(harness, aws, ros):
    """Own to-ROS row of the allowlists file, working; then disconnect the bridge;
    yields the status-history mark.

    While the bridge cannot reconnect, a parameter's desired value is set and a
    job is created."""
    consumer = ros.listen(ROS_TOPIC)  # the row is active only once its topic has one
    try:
        assert wait_until(lambda: harness.send_to_robot(
            ROS_TOPIC, iot_topic=AFTER_RECONNECT_IOT_TOPIC, timeout_sec=5)[0], 60, 1), \
            f'{ROS_TOPIC} not bridged before the disconnect'
        mark = ros.connected_mark()
        aws.disconnect_thing()
        try:
            wait_until(lambda: False in ros.connected_since(mark), 20, 1)
            aws.update_shadow(PARAMETERS_TARGET_SHADOW,
                              {'desired': {'e2e_offline_value': OFFLINE_VALUE}})
            OFFLINE_JOB['id'] = aws.create_job(f'offline-{harness.run_id}',
                                               {'ros_action': '/fibonacci', 'goal': {'order': 5}})
            OFFLINE['history'] = ros.connected_since(mark)
        finally:
            aws.allow_thing_to_connect()
        yield mark
    finally:
        consumer.close()


def test_connected_goes_false(ros, connection_mark):
    assert wait_until(lambda: False in ros.connected_since(connection_mark), 20, 1)


def test_stays_offline_while_the_certificate_is_inactive(connection_mark):
    history = OFFLINE['history']
    assert False in history and True not in history[history.index(False):], \
        f'reconnected while the certificate was inactive: {history}'


def test_connected_comes_back(ros, connection_mark):
    def recovered():
        history = ros.connected_since(connection_mark)
        return False in history and True in history[history.index(False):]
    assert wait_until(recovered, 60, 2)


def test_subscriptions_survive(harness, connection_mark):
    arrived, _ = harness.send_to_robot(ROS_TOPIC, iot_topic=AFTER_RECONNECT_IOT_TOPIC)
    assert arrived


def test_parameter_set_while_offline_reaches_node(ros, connection_mark):
    assert wait_until(
        lambda: ros.get_parameter(PARAMETERS_TARGET_NODE, 'e2e_offline_value') == OFFLINE_VALUE,
        60, 2)


def test_job_created_while_offline_runs(aws, connection_mark):
    execution = aws.wait_job(OFFLINE_JOB['id'], 120)
    assert execution.get('status') == 'SUCCEEDED', execution
    result = aws.job_detail(execution, 'result') or {}
    assert result.get('sequence') == [0, 1, 1, 2, 3, 5], execution
