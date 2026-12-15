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

"""One process, one MQTT connection and the expected ROS names. That the
connection stays up with all nodes sharing it (two connections with the same
client ID would keep knocking each other offline) is checked over the whole run
by test_9_bridge_log."""

from helpers.areas import BRIDGE_NODES


def test_all_nodes_present_under_namespace(ros):
    missing = set(BRIDGE_NODES) - ros.node_names()
    assert not missing, f'missing from the ROS graph: {sorted(missing)}'


def test_connected_is_latched_true(ros):
    assert ros.connected() is True
