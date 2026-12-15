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

"""The IoT Commands the tests run, provisioned once by e2e_tests/provision.py.

A Command's ID is `<thing>-<name>`: Commands belong to the account, not to a
thing, so each test thing gets its own. A dynamic Command's payload template
names its parameters with `param()`; each execution passes their values. A
template value that is exactly one placeholder is replaced by the value with
its type (a BOOLEAN stays a JSON boolean, an INTEGER a number).
"""

import json


def param(name):
    return '${aws:iot:commandexecution::parameter:%s}' % name


UPLOADER = '/aws_iot_bridge/rosbag_uploader'

# name -> {'template': ..., 'parameters': [(name, type, default or None)]}
#      or {'payload': ...} for a Command whose payload never changes.
COMMANDS = {
    'add-two-ints': {
        'template': {'ros_service': '/add_two_ints',
                     'request': {'a': param('a'), 'b': param('b')}},
        'parameters': [('a', 'INTEGER', None), ('b', 'INTEGER', None)]},
    'service-not-running': {
        'payload': {'ros_service': '/e2e_no_such_service', 'request': {'a': 1, 'b': 2}}},
    'not-allowlisted': {
        'payload': {'ros_service': '/e2e_not_allowlisted'}},
    'set-bool': {
        'template': {'ros_service': '/e2e_set_bool', 'request': {'data': param('data')}},
        'parameters': [('data', 'BOOLEAN', None)]},
    'trigger': {
        'template': {'ros_service': param('ros_service')},
        'parameters': [('ros_service', 'STRING', None)]},
    'trigger-to-s3': {
        'template': {'ros_service': param('ros_service'),
                     'response_s3_presigned_url': param('s3_presigned_url')},
        'parameters': [('ros_service', 'STRING', None), ('s3_presigned_url', 'STRING', None)]},
    'rosbag-pause': {
        'template': {'ros_service': param('recorder_node') + '/pause'},
        'parameters': [('recorder_node', 'STRING', '/rosbag2_recorder')]},
    'rosbag-resume': {
        'template': {'ros_service': param('recorder_node') + '/resume'},
        'parameters': [('recorder_node', 'STRING', '/rosbag2_recorder')]},
    'rosbag-snapshot': {
        'template': {'ros_service': param('recorder_node') + '/snapshot'},
        'parameters': [('recorder_node', 'STRING', '/rosbag2_recorder')]},
    'rosbag-upload': {
        'template': {'ros_service': UPLOADER + '/upload',
                     'request': {'s3_presigned_url': param('s3_presigned_url'),
                                 'bag_path': param('bag_path'),
                                 'delete_after_upload': param('delete_after_upload')}},
        'parameters': [('s3_presigned_url', 'STRING', None), ('bag_path', 'STRING', None),
                       ('delete_after_upload', 'BOOLEAN', False)]},
    'rosbag-list': {
        'template': {'ros_service': UPLOADER + '/list',
                     'request': {'max_bags': param('max_bags')}},
        'parameters': [('max_bags', 'INTEGER', 100)]},
    'rosbag-snapshot-and-upload': {
        'template': {'ros_service': UPLOADER + '/snapshot_and_upload',
                     'request': {'s3_presigned_url': param('s3_presigned_url'),
                                 'delete_after_upload': param('delete_after_upload')}},
        'parameters': [('s3_presigned_url', 'STRING', None),
                       ('delete_after_upload', 'BOOLEAN', False)]},
}

_VALUE_KEY = {'STRING': 'S', 'BOOLEAN': 'B', 'INTEGER': 'I', 'LONG': 'L', 'DOUBLE': 'D'}


def command_id(thing, name):
    return f'{thing}-{name}'


def typed(name, values):
    """An execution's `parameters` for Command `name` from plain values."""
    types = {p: t for p, t, _ in COMMANDS[name].get('parameters', [])}
    unknown = set(values) - set(types)
    if unknown:
        raise ValueError(f'command {name} has no parameter(s) {sorted(unknown)}')
    return {p: {_VALUE_KEY[types[p]]: value} for p, value in values.items()}


def create_request(name):
    """CreateCommand's arguments for Command `name`, apart from the ID and tags."""
    spec = COMMANDS[name]
    if 'payload' in spec:
        return {'payload': {'content': json.dumps(spec['payload']).encode(),
                            'contentType': 'application/json'}}
    parameters = []
    for p, kind, default in spec['parameters']:
        entry = {'name': p, 'type': kind}
        if default is not None:
            entry['defaultValue'] = {_VALUE_KEY[kind]: default}
        parameters.append(entry)
    return {'payloadTemplate': json.dumps(spec['template']),
            'preprocessor': {'awsJsonSubstitution': {'outputFormat': 'JSON'}},
            'mandatoryParameters': parameters}


def matches(name, existing):
    """Whether GetCommand's answer `existing` is Command `name` as defined here."""
    spec = COMMANDS[name]
    if 'payload' in spec:
        content = existing.get('payload', {}).get('content')
        return content is not None and json.loads(content) == spec['payload']
    if 'payloadTemplate' not in existing:
        return False
    have = sorted((p['name'], p.get('type'), json.dumps(p.get('defaultValue'), sort_keys=True))
                  for p in existing.get('mandatoryParameters', []))
    want = sorted((p['name'], p['type'], json.dumps(p.get('defaultValue'), sort_keys=True))
                  for p in create_request(name)['mandatoryParameters'])
    return json.loads(existing['payloadTemplate']) == spec['template'] and have == want
