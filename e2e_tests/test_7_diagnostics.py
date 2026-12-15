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

"""/diagnostics reaches the `aws_iot_bridge_diagnostics` shadow: a WARN with its message,
hardware_id and values, the overall rollup and the summary; then a level change
right after it, which waits for the 10 s (hardcoded) level interval. What is
pure logic of the reporter (which changes count, the rollup, the 300 s interval
for values) is left to its unit tests.

When a report went out is read from the shadow's metadata (the time AWS took
each reported field, in seconds): every report holds all components."""

from helpers.areas import DIAGNOSTICS_SHADOW
from helpers.ros import ERROR, WARN
from helpers.util import wait_until

WORST_FIRST = ('ERROR', 'WARN', 'STALE', 'OK')


def _shadow(aws):
    return aws.get_shadow(DIAGNOSTICS_SHADOW) or {}


def _reported(aws):
    return _shadow(aws).get('state', {}).get('reported', {})


def _component(aws, name):
    return _reported(aws).get('components', {}).get(name, {})


def _reported_at(aws, name):
    """When the report holding component `name`'s current level went out."""
    metadata = _shadow(aws).get('metadata', {}).get('reported', {})
    return metadata.get('components', {}).get(name, {}).get('level', {}).get('timestamp')


def _probe(harness):
    return f'e2e_{harness.run_id}: probe'


def _rollup_matches(state):
    """overall is the worst level of the components, summary their count by level."""
    levels = [c.get('level') for c in state.get('components', {}).values()]
    counts = {level: levels.count(level) for level in WORST_FIRST}
    worst = next((level for level in WORST_FIRST if counts[level]), None)
    return bool(levels) and state.get('overall') == worst and state.get('summary') == counts


def test_warning_reaches_shadow(harness, aws, ros):
    name = _probe(harness)
    ros.publish_diagnostic(name, WARN, 'e2e test probe', {'probe': 1})

    def has_warning():
        component = _component(aws, name)
        return (component.get('level') == 'WARN'
                and component.get('message') == 'e2e test probe'
                and component.get('hardware_id') == 'e2e-test'
                and component.get('values', {}).get('probe') == '1')
    assert wait_until(has_warning, 30, 2), _reported(aws)
    assert _rollup_matches(_reported(aws)), _reported(aws)


def test_level_change_right_after_a_report_waits_for_the_10_s_interval(harness, aws, ros):
    """The probe's WARN was just reported; without the interval its ERROR would be
    reported within seconds of that."""
    name = _probe(harness)
    assert _component(aws, name).get('level') == 'WARN', 'test_warning_reaches_shadow failed'
    before = _reported_at(aws, name)
    ros.publish_diagnostic(name, ERROR, 'e2e test probe', {'probe': 1}, duration_sec=1.5)
    assert wait_until(lambda: _component(aws, name).get('level') == 'ERROR', 30, 1), \
        _component(aws, name)
    gap = _reported_at(aws, name) - before
    assert 9 <= gap <= 20, f'{gap} s between the reports'
