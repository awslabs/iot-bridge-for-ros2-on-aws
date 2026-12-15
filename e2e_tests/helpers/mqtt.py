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

"""Second MQTT clients on the thing's certificate (an observer, and one that ends
Command executions as the thing)."""

import contextlib
import json
import logging
import threading

import paho.mqtt.client as mqtt

_LOG = logging.getLogger(__name__)


class Watch:
    """The messages an observer subscription received: (topic, payload bytes, the
    QoS it was delivered at)."""

    def __init__(self):
        self._lock = threading.Lock()
        self._messages = []
        self._subscribed = threading.Event()

    def _add(self, message):
        with self._lock:
            self._messages.append((message.topic, message.payload, message.qos))

    def messages(self):
        with self._lock:
            return list(self._messages)


class Mqtt:

    def __init__(self, connection, observer_client_id):
        self._conn = connection
        self._observer_client_id = observer_client_id

    def _client(self, client_id, reconnect=True):
        client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id=client_id,
                             protocol=mqtt.MQTTv311, clean_session=True,
                             reconnect_on_failure=reconnect)
        client.tls_set(ca_certs=self._conn.root_ca_file, certfile=self._conn.certificate_file,
                       keyfile=self._conn.private_key_file)
        return client

    @contextlib.contextmanager
    def watch(self, topic):
        """Subscribe as the observer, at qos 1, for the `with` block; yields a
        Watch, which holds every message received once the subscription is acked.
        The thing's IoT policy must let the observer client ID connect and
        subscribe to the topic.
        Raises if the broker does not ack the subscription within 10 s."""
        watch = Watch()
        client = self._client(self._observer_client_id)

        def on_connect(client_, userdata, flags, reason_code, properties):
            client_.subscribe(topic, qos=1)

        client.on_connect = on_connect
        client.on_subscribe = lambda *args: watch._subscribed.set()
        client.on_message = lambda client_, userdata, message: watch._add(message)
        client.connect(self._conn.iot_endpoint, 8883, keepalive=30)
        client.loop_start()
        try:
            if not watch._subscribed.wait(10):
                raise RuntimeError(f'observer subscription to {topic} not acked')
            yield watch
        finally:
            client.disconnect()
            client.loop_stop()

    def end_command_executions(self, thing_name, execution_ids):
        """Report each Command execution FAILED, as the thing (its client ID: the
        bridge must be stopped). The device may end an execution the cloud timed
        out, which makes it terminal, and so deletable.
        Raises if the broker does not accept the connection.
        """
        connected = threading.Event()
        client = self._client(thing_name, reconnect=False)
        client.on_connect = lambda client_, userdata, flags, reason_code, properties: (
            connected.set())
        client.connect(self._conn.iot_endpoint, 8883, keepalive=30)
        client.loop_start()
        try:
            if not connected.wait(10):
                raise RuntimeError(f'connecting as {thing_name} was not accepted')
            for execution_id in execution_ids:
                doc = {'executionId': execution_id, 'status': 'FAILED',
                       'statusReason': {'reasonCode': 'E2E_CLEANUP',
                                        'reasonDescription': 'never answered; ended by the '
                                                             'e2e cleanup'}}
                topic = f'$aws/commands/things/{thing_name}/executions/{execution_id}/response/json'
                client.publish(topic, json.dumps(doc), qos=1).wait_for_publish(10)
        finally:
            client.disconnect()
            client.loop_stop()
