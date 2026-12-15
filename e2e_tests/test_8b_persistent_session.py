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

"""Persistent-session resumption: disconnect the bridge as test_8 does, but keep
its session on AWS; a QoS 1 message published to a topic it subscribes while it
is offline is queued by AWS and delivered once the bridge resumes the session.
Standalone only: under Greengrass the runtime owns the MQTT session."""

import uuid

import pytest

from helpers.areas import AFTER_RESUME_IOT_TOPIC, AFTER_RESUME_ROS_TOPIC
from helpers.util import wait_until

ROS_TOPIC = AFTER_RESUME_ROS_TOPIC
RESUMED = r'connected to AWS IoT \(session resumed\)'


@pytest.fixture(scope='module')
def offline_message(harness, aws, ros):
    """Own to-ROS row of the allowlists file, working; disconnect the bridge keeping
    its session, publish a message while it cannot reconnect; yields (ROS listener,
    message, number of resumed lines in the bridge log before)."""
    if harness.runtime != 'standalone':
        pytest.skip('under Greengrass the runtime owns the MQTT session')
    listener = ros.listen(ROS_TOPIC)  # the row is active only once its topic has one
    try:
        assert wait_until(lambda: harness.send_to_robot(
            ROS_TOPIC, iot_topic=AFTER_RESUME_IOT_TOPIC, timeout_sec=5)[0], 60, 1), \
            f'{ROS_TOPIC} not bridged before the disconnect'
        resumed_before = len(harness.bridge_log_lines(RESUMED))
        mark = ros.connected_mark()
        message = f'e2e-{harness.run_id}-{uuid.uuid4().hex[:8]}'
        aws.disconnect_thing(clean_session=False)
        try:
            assert wait_until(lambda: False in ros.connected_since(mark), 20, 1), \
                'the bridge did not go offline'
            aws.publish(harness.iot_topic(AFTER_RESUME_IOT_TOPIC), {'data': message})
        finally:
            aws.allow_thing_to_connect()
        yield listener, message, resumed_before
    finally:
        listener.close()


def test_session_is_resumed(harness, offline_message):
    _, _, before = offline_message
    assert wait_until(lambda: len(harness.bridge_log_lines(RESUMED)) > before, 60, 2), \
        'the bridge did not log a resumed session'


def test_message_published_while_offline_is_delivered(offline_message):
    listener, message, _ = offline_message
    assert wait_until(lambda: listener.received(message), 60, 1), \
        'the message queued in the session never reached ROS'
