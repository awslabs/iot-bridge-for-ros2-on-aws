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

"""The uploader Commands, executed while the services bridge shares the
connection — so SUCCEEDED also proves the commands router sent them to the
uploader. The tests pass their presigned URLs as execution parameters."""

import os
import time

import pytest

MCAP_MAGIC = b'\x89MCAP0\r\n'  # what a bag file starts with


@pytest.fixture(scope='module')
def s3(harness):
    return harness.s3_target()  # (bucket, region); errors here if the bucket is missing


def test_rosbag_upload(harness, aws, s3):
    probe = harness.bag_dir / 'upload_probe.mcap'  # a bag file starts with the MCAP magic
    probe.write_bytes(b'\x89MCAP0\r\n' + os.urandom(65536))
    key = f'e2e/{harness.run_id}/rosbag_upload.mcap'

    execution = aws.run_command('rosbag-upload', 90, s3_presigned_url=aws.presign_put(*s3, key),
                                bag_path=str(probe), delete_after_upload=False)

    assert execution.get('status') == 'SUCCEEDED', execution
    assert aws.get_object(*s3, key) == probe.read_bytes(), 'S3 object missing or differs'


def test_rosbag_upload_refuses_every_other_path_alike(harness, aws, s3):
    # A bag outside the bag directory and a missing file get the same answer, and
    # the bag is neither uploaded nor deleted.
    outside = harness.run_dir / 'outside_probe.mcap'
    outside.write_bytes(b'\x89MCAP0\r\n' + os.urandom(1024))
    key = f'e2e/{harness.run_id}/refused.mcap'
    reasons = []
    for path in (outside, harness.bag_dir / 'missing.mcap'):
        execution = aws.run_command(
            'rosbag-upload', 90, s3_presigned_url=aws.presign_put(*s3, key),
            bag_path=str(path), delete_after_upload=True)
        assert execution.get('status') == 'FAILED', execution
        reasons.append(execution.get('statusReason'))

    assert reasons[0] == reasons[1], reasons
    assert reasons[0].get('reasonCode') == 'INVALID_REQUEST', reasons
    assert outside.exists(), 'the refused bag was deleted'
    assert aws.get_object(*s3, key) is None, 'a refused bag reached S3'


def test_rosbag_list_gives_the_paths_to_upload(harness, aws, s3):
    # Two bags, one in a subdirectory, the newer one listed first; a bag outside
    # the bag directory is not listed. The newer one is then uploaded by the
    # path the listing gave.
    older = harness.bag_dir / 'list_probe_older.mcap'
    older.write_bytes(MCAP_MAGIC + os.urandom(1024))
    (harness.bag_dir / 'list_run').mkdir(exist_ok=True)
    newer = harness.bag_dir / 'list_run' / 'list_probe_newer.mcap'
    newer.write_bytes(MCAP_MAGIC + os.urandom(2048))
    now = time.time()
    os.utime(older, (now - 60, now - 60))
    os.utime(newer, (now, now))
    outside = harness.run_dir / 'outside_list_probe.mcap'
    outside.write_bytes(MCAP_MAGIC + os.urandom(1024))

    execution = aws.run_command('rosbag-list', 90)

    assert execution.get('status') == 'SUCCEEDED', execution
    listing = aws.command_result(execution) or {}
    bags = listing.get('bags', [])
    paths = [bag['bag_path'] for bag in bags]
    assert str(newer) in paths and str(older) in paths, listing
    assert paths.index(str(newer)) < paths.index(str(older)), 'not newest first'
    sizes = {bag['bag_path']: bag['bytes'] for bag in bags}
    assert sizes[str(newer)] == newer.stat().st_size, listing
    assert sizes[str(older)] == older.stat().st_size, listing
    assert all(not path.endswith('outside_list_probe.mcap') for path in paths), listing

    key = f'e2e/{harness.run_id}/rosbag_list_newer.mcap'
    execution = aws.run_command('rosbag-upload', 90, s3_presigned_url=aws.presign_put(*s3, key),
                                bag_path=str(newer), delete_after_upload=False)
    assert execution.get('status') == 'SUCCEEDED', execution
    assert aws.get_object(*s3, key) == newer.read_bytes(), 'S3 object missing or differs'


def test_rosbag_snapshot_and_upload(harness, aws, s3):
    # nosemgrep: arbitrary-sleep -- let the rolling buffer collect messages
    time.sleep(3)  # let the rolling buffer collect some /chatter
    key = f'e2e/{harness.run_id}/snapshot.mcap'

    execution = aws.run_command('rosbag-snapshot-and-upload', 90,
                                s3_presigned_url=aws.presign_put(*s3, key),
                                delete_after_upload=True)

    assert execution.get('status') == 'SUCCEEDED', execution
    data = aws.get_object(*s3, key)
    assert data is not None and data[1:5] == b'MCAP', 'S3 object is not an MCAP bag'
