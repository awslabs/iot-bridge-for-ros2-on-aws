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

"""Mirror a running node's parameters to its named shadow, then set a parameter
from the cloud (desired) and see it land on the node and in reported; set
parameters on the robot and see them reported (and undone if desired sets
them). Target: the stock /parameter_blackboard (accepts any parameter). Last,
a second blackboard whose allowlist entry has a `parameters` list."""

# Test values and run ids that must not repeat; not used for security.
import random
import time

from helpers.areas import (PARAMETERS_DECLARED_DOUBLE, PARAMETERS_SUBSET_NODE,
                           PARAMETERS_SUBSET_SHADOW, PARAMETERS_TARGET_NODE,
                           PARAMETERS_TARGET_SHADOW)
from helpers.util import wait_until


def test_every_allowlist_entry_applied(harness):
    """The bridge mirrors every node of the allowlists file's parameters section."""
    problems = harness.allowlist_not_applied(
        'parameters', 'parameters_bridge', r'parameters_bridge mirroring (\d+) node\(s\)')
    assert not problems, problems


def test_target_shadow_created(aws):
    assert wait_until(lambda: aws.get_shadow(PARAMETERS_TARGET_SHADOW), 30, 2)


def test_desired_reaches_node_and_reported(aws, ros):
    value = random.randint(1000, 33767)  # nosec B311
    aws.update_shadow(PARAMETERS_TARGET_SHADOW, {'desired': {'e2e_test_value': value}})

    assert wait_until(
        lambda: ros.get_parameter(PARAMETERS_TARGET_NODE, 'e2e_test_value') == value, 30, 2)

    assert wait_until(lambda: _reported(aws).get('e2e_test_value') == value, 30, 2)


def test_whole_number_for_a_double_parameter_is_set_as_a_double(aws, ros):
    value = random.randint(2, 1000)  # a JSON integer  # nosec B311
    aws.update_shadow(PARAMETERS_TARGET_SHADOW, {'desired': {PARAMETERS_DECLARED_DOUBLE: value}})

    assert wait_until(
        lambda: ros.get_parameter(PARAMETERS_TARGET_NODE, PARAMETERS_DECLARED_DOUBLE) == value,
        30, 2)
    assert isinstance(ros.get_parameter(PARAMETERS_TARGET_NODE, PARAMETERS_DECLARED_DOUBLE), float)
    assert wait_until(lambda: _reported(aws).get(PARAMETERS_DECLARED_DOUBLE) == value, 30, 2)


def test_value_that_does_not_fit_its_parameter_is_reported_in_status(aws, ros):
    before = ros.get_parameter(PARAMETERS_TARGET_NODE, PARAMETERS_DECLARED_DOUBLE)
    aws.update_shadow(PARAMETERS_TARGET_SHADOW, {'desired': {PARAMETERS_DECLARED_DOUBLE: 'fast'}})

    def status():
        return _reported(aws).get('_status', {}).get(PARAMETERS_DECLARED_DOUBLE, {})
    assert wait_until(lambda: status().get('reason') == 'expected a number, got "fast"', 30, 2), \
        status()
    assert status().get('successful') is False
    assert ros.get_parameter(PARAMETERS_TARGET_NODE, PARAMETERS_DECLARED_DOUBLE) == before

    # A value that fits is set, and the failure is removed from _status.
    aws.update_shadow(PARAMETERS_TARGET_SHADOW, {'desired': {PARAMETERS_DECLARED_DOUBLE: 0.25}})
    assert wait_until(
        lambda: ros.get_parameter(PARAMETERS_TARGET_NODE, PARAMETERS_DECLARED_DOUBLE) == 0.25,
        30, 2)
    assert wait_until(
        lambda: PARAMETERS_DECLARED_DOUBLE not in _reported(aws).get('_status', {}), 30, 2), \
        _reported(aws).get('_status')


def _reported(aws, shadow=PARAMETERS_TARGET_SHADOW):
    doc = aws.get_shadow(shadow) or {}
    return doc.get('state', {}).get('reported', {})


def test_local_change_without_a_desired_value_is_reported_and_kept(aws, ros):
    value = random.randint(1000, 33767)  # nosec B311
    assert ros.set_parameter(PARAMETERS_TARGET_NODE, 'e2e_local_value', value)

    assert wait_until(lambda: _reported(aws).get('e2e_local_value') == value, 30, 2), _reported(aws)
    assert ros.get_parameter(PARAMETERS_TARGET_NODE, 'e2e_local_value') == value


def test_local_change_to_a_desired_value_is_undone(aws, ros):
    wanted = random.randint(1000, 33767)  # nosec B311
    aws.update_shadow(PARAMETERS_TARGET_SHADOW, {'desired': {'e2e_cloud_value': wanted}})
    assert wait_until(lambda: _reported(aws).get('e2e_cloud_value') == wanted, 30, 2)

    assert ros.set_parameter(PARAMETERS_TARGET_NODE, 'e2e_cloud_value', wanted + 1)
    # The change is reported, AWS sends a delta, and the bridge sets desired again.
    assert wait_until(
        lambda: ros.get_parameter(PARAMETERS_TARGET_NODE, 'e2e_cloud_value') == wanted, 30, 1)
    assert wait_until(lambda: _reported(aws).get('e2e_cloud_value') == wanted, 30, 2)

    # And it settles: the repeated delta is not acted on again and again.
    version = aws.get_shadow(PARAMETERS_TARGET_SHADOW)['version']
    # nosemgrep: arbitrary-sleep -- observation window: the shadow must stay unchanged
    time.sleep(5)
    assert aws.get_shadow(PARAMETERS_TARGET_SHADOW)['version'] == version


def test_crashed_and_restarted_node_gets_desired_again(aws, ros, harness):
    value = random.randint(1000, 33767)  # nosec B311
    aws.update_shadow(PARAMETERS_TARGET_SHADOW, {'desired': {'e2e_restart_value': value}})
    assert wait_until(
        lambda: ros.get_parameter(PARAMETERS_TARGET_NODE, 'e2e_restart_value') == value, 30, 2)

    # The new instance starts without the parameter; only the bridge can set it.
    harness.crash_and_restart_peer('blackboard')
    assert wait_until(
        lambda: ros.get_parameter(PARAMETERS_TARGET_NODE, 'e2e_restart_value') == value, 30, 1)


def test_parameters_subset_limits_what_is_mirrored(aws, ros):
    """The subset node's entry lists the parameters mirrored (e2e_subset_in and
    e2e_local_in): a desired value is set, and a local change reported, only for those."""
    node, shadow = PARAMETERS_SUBSET_NODE, PARAMETERS_SUBSET_SHADOW
    inside, outside = random.randint(1000, 33767), random.randint(1000, 33767)  # nosec B311
    aws.update_shadow(shadow, {'desired': {'e2e_subset_in': inside, 'e2e_subset_out': outside}})
    assert wait_until(lambda: ros.get_parameter(node, 'e2e_subset_in') == inside, 30, 2)
    assert ros.get_parameter(node, 'e2e_subset_out') is None

    # A local change: reported inside the subset, not outside it.
    assert ros.set_parameter(node, 'e2e_local_out', outside)
    assert ros.set_parameter(node, 'e2e_local_in', inside)
    assert wait_until(lambda: _reported(aws, shadow).get('e2e_local_in') == inside, 30, 2), \
        _reported(aws, shadow)
    assert 'e2e_local_out' not in _reported(aws, shadow)
