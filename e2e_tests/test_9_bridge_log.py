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

"""Whole-run checks on the bridge log (run after every other test)."""

DISCONNECTED = 'disconnected from AWS IoT'


def test_connection_dropped_only_when_the_tests_dropped_it(harness, aws):
    """All nodes share one connection, which stays up for the whole run except
    where test_8 and test_8b disconnect the thing on purpose."""
    drops = harness.bridge_log_lines(DISCONNECTED)
    assert len(drops) == aws.forced_disconnects, \
        f'{len(drops)} disconnect(s), {aws.forced_disconnects} forced by the tests: {drops}'


def test_no_errors_in_bridge_log(harness):
    errors = harness.bridge_log_lines(r'\[(ERROR|FATAL)\]')
    assert not errors, f'{len(errors)} ERROR/FATAL line(s), e.g.: {errors[0][:200]}'


def test_job_updates_accepted(harness):
    """AWS accepted every job update, feedback updates included."""
    rejected = harness.bridge_log_lines('job execution update rejected')
    assert not rejected, f'{len(rejected)} job update(s) rejected, e.g.: {rejected[0][:300]}'


def test_log_level_reaches_every_node(harness):
    """The harness starts the bridge with log_level debug: DEBUG lines come from the
    transport and from the nodes' own loggers."""
    for logger in ('transport', 'services_bridge', 'topics_bridge', 'parameters_bridge',
                   'actions_bridge'):
        assert harness.bridge_log_lines(rf'\[DEBUG\] \[[0-9.]+\] \[aws_iot_bridge\.{logger}\]'), \
            f'no DEBUG line from aws_iot_bridge.{logger}'
