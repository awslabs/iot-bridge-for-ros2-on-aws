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

"""ROS -> IoT Core and IoT Core -> ROS through the allowlists file's rows (IoT
Core -> ROS also by Direct Messaging). Then two rows outside the thing's IoT
policy: AWS refuses their QoS 1 publish and their subscription, the bridge logs
both refusals, and the connection stays up. Last, the rows' settings (throttle_hz,
qos, a wildcard filter)."""

import json
import time

import pytest

from helpers.areas import (FAST_IOT_TOPIC, FILTERED_ROS_TOPIC, QOS0_IOT_TOPIC, QOS0_ROS_TOPIC,
                           REFUSED_TO_CLOUD_IOT_TOPIC, REFUSED_TO_ROBOT_IOT_TOPIC,
                           REFUSED_TO_ROBOT_ROS_TOPIC, TO_CLOUD_IOT_TOPIC, TO_ROBOT_ROS_TOPIC,
                           UNTHROTTLED_IOT_TOPIC)
from helpers.util import wait_until

NOT_AUTHORIZED = '0x87'
DISCONNECTED = 'disconnected from AWS IoT'


@pytest.fixture(scope='module', autouse=True)
def robot_consumers(ros):
    """What the robot has: subscribers on the to-ROS rows' topics. A row takes its
    type from its ROS peers, so it is active only once they exist."""
    listeners = [ros.listen(topic)
                 for topic in (TO_ROBOT_ROS_TOPIC, REFUSED_TO_ROBOT_ROS_TOPIC, QOS0_ROS_TOPIC,
                               FILTERED_ROS_TOPIC)]
    yield
    for listener in listeners:
        listener.close()


def test_every_allowlist_entry_applied(harness):
    """The bridge applied every row of the allowlists file's topics section."""
    problems = harness.allowlist_not_applied(
        'topics', 'topics_bridge', r'topics_bridge: (\d+) mapping\(s\) configured')
    assert not problems, problems


def test_to_cloud(harness):
    """At the row's default MQTT qos, 0: the observer subscribes at qos 1, so it gets
    each message at the qos it was published with."""
    topic = harness.iot_topic(TO_CLOUD_IOT_TOPIC)
    with harness.mqtt.watch(topic) as watch:
        assert wait_until(watch.messages, 20, 0.5), f'nothing on {topic} in 20 s'
        _, payload, qos = watch.messages()[0]
    assert json.loads(payload)['data'].startswith('Hello World')
    assert qos == 0


def test_to_robot(harness):
    arrived, _ = harness.send_to_robot(TO_ROBOT_ROS_TOPIC)
    assert arrived


@pytest.mark.parametrize('via', ['direct', 'direct_confirmed'])
def test_to_robot_by_direct_message(harness, via):
    arrived, _ = harness.send_to_robot(TO_ROBOT_ROS_TOPIC, via=via)
    assert arrived


# --- rows the IoT policy refuses -----------------------------------------------------

def standalone_only(harness):
    if harness.runtime != 'standalone':
        pytest.skip('under Greengrass the runtime sends the PUBLISH and SUBSCRIBE; the bridge '
                    'does not see their acknowledgements')


def test_publish_refused_by_the_policy_is_logged(harness):
    standalone_only(harness)
    topic = harness.iot_topic(REFUSED_TO_CLOUD_IOT_TOPIC)
    assert wait_until(lambda: harness.bridge_log_lines(
        rf'PUBLISH {topic} REJECTED by AWS IoT: reason code {NOT_AUTHORIZED}'), 20, 1), \
        f'no refused PUBACK logged for {topic}'


def test_subscription_refused_by_the_policy_is_logged(harness):
    standalone_only(harness)
    topic = harness.iot_topic(REFUSED_TO_ROBOT_IOT_TOPIC)
    assert wait_until(lambda: harness.bridge_log_lines(
        rf'SUBSCRIBE {topic} REJECTED by AWS IoT: reason code {NOT_AUTHORIZED}'), 20, 1), \
        f'no refused SUBACK logged for {topic}'


def test_refusals_keep_the_connection(harness, aws, ros):
    """MQTT5 answers a refused QoS 1 publish and a refused subscription with a reason
    code and keeps the connection (a refused QoS 0 publish would close it). The
    refused rows are in the file, so the bridge has been refused since it started."""
    mark = ros.connected_mark()
    # nosemgrep: arbitrary-sleep -- observation window: more refused publishes
    time.sleep(5)  # a few more refused publishes (the publisher publishes every second)
    assert False not in ros.connected_since(mark), 'the bridge went offline'
    assert len(harness.bridge_log_lines(DISCONNECTED)) == aws.forced_disconnects, \
        'the bridge disconnected'
    arrived, _ = harness.send_to_robot(TO_ROBOT_ROS_TOPIC)
    assert arrived, 'the allowed to_robot row stopped working'


# --- the rows' settings ---------------------------------------------------------------

def _count(harness, iot_topic, seconds):
    """The messages the observer receives on `iot_topic` in `seconds`."""
    with harness.mqtt.watch(harness.iot_topic(iot_topic)) as watch:
        time.sleep(seconds)
        return watch.messages()


def test_throttle_limits_the_rate_to_the_cloud_at_the_rows_qos(harness):
    """The 10 Hz publisher's row has throttle_hz 2 and qos 1."""
    messages = _count(harness, FAST_IOT_TOPIC, 5)
    assert 7 <= len(messages) <= 13, f'{len(messages)} messages in 5 s, not about 10'
    assert {qos for *_, qos in messages} == {1}


def test_row_with_throttle_hz_0_is_not_throttled(harness):
    """Another 10 Hz publisher, its row with throttle_hz 0."""
    messages = _count(harness, UNTHROTTLED_IOT_TOPIC, 5)
    assert len(messages) >= 35, f'{len(messages)} messages in 5 s, not about 50 (unlimited)'


def test_to_ros_rows_with_qos_0_and_a_wildcard_filter(harness):
    arrived, _ = harness.send_to_robot(QOS0_ROS_TOPIC, iot_topic=QOS0_IOT_TOPIC)
    assert arrived, f'not delivered to {QOS0_ROS_TOPIC}'
    for level in ('a', 'b'):
        arrived, _ = harness.send_to_robot(
            FILTERED_ROS_TOPIC, iot_topic=f'cmd/{{thing}}/e2e/filtered/{level}')
        assert arrived, f'filtered/{level} not delivered to {FILTERED_ROS_TOPIC}'
    if harness.runtime == 'standalone':  # under Greengrass the runtime subscribes
        topic = harness.iot_topic(QOS0_IOT_TOPIC)
        assert harness.bridge_log_lines(rf'SUBSCRIBE {topic} \(qos 0\)'), \
            f'{topic} not subscribed at qos 0'
