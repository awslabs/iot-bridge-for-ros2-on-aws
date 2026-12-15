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

"""The cloud side: shadows, Commands, Jobs, S3 and IoT Core publish.

The thing is dedicated to these tests (preflight() checks provision.py's mark), so a
run starts by wiping it (reset_thing(): every shadow deleted, pending job
executions cancelled) and leaves its shadows in place at the end for inspection.
The Commands, executions, Jobs and S3 objects a run creates are recorded and
removed by cleanup().
"""

import json
import logging
import time

import boto3
from botocore.config import Config

from . import commands
from .settings import MARKER_KEY, MARKER_VALUE, TEST_PREFIX, jobs_upload_role
from .util import SetupError

_LOG = logging.getLogger(__name__)

COMMAND_TERMINAL = {'SUCCEEDED', 'FAILED', 'REJECTED', 'TIMED_OUT'}
COMMAND_EXECUTION_TIMEOUT_SEC = 60
JOB_TERMINAL = {'SUCCEEDED', 'FAILED', 'REJECTED', 'TIMED_OUT', 'CANCELED', 'REMOVED'}


class AwsIot:

    def __init__(self, connection):
        self._conn = connection
        self._session = boto3.session.Session(region_name=connection.region)
        self._iot = self._session.client('iot')
        self._data = self._session.client(
            'iot-data', endpoint_url=f'https://{connection.iot_endpoint}')
        self._jobs_data = None  # needs the iot:Jobs endpoint; set in preflight()
        self._s3 = {}           # region -> client
        self.account = None
        self.thing_arn = None
        self._certificate_id = None
        self._executions = []
        self._jobs = []
        self._s3_objects = []  # (bucket, key)
        self.forced_disconnects = 0  # disconnect_thing() calls

    @property
    def thing(self):
        return self._conn.thing_name

    def preflight(self):
        try:
            self.account = self._session.client('sts').get_caller_identity()['Account']
        except Exception as error:
            raise SetupError(f'no usable AWS credentials: {error}') from error
        ats = self._iot.describe_endpoint(endpointType='iot:Data-ATS')['endpointAddress']
        if ats != self._conn.iot_endpoint:
            raise SetupError(
                f'your AWS credentials are for account {self.account}/{self._conn.region} '
                f'(endpoint {ats}), not the params endpoint {self._conn.iot_endpoint}')
        jobs = self._iot.describe_endpoint(endpointType='iot:Jobs')['endpointAddress']
        self._jobs_data = self._session.client('iot-jobs-data', endpoint_url=f'https://{jobs}')
        try:
            thing = self._iot.describe_thing(thingName=self.thing)
        except self._iot.exceptions.ResourceNotFoundException as error:
            raise SetupError(f'thing {self.thing} not found in {self.account}') from error
        if thing.get('attributes', {}).get(MARKER_KEY) != MARKER_VALUE:
            raise SetupError(
                f'thing {self.thing} was not created by e2e_tests/provision.py. The tests '
                f'delete all of the thing\'s shadows, so they only run on a dedicated test '
                f'thing; create one with: python e2e_tests/provision.py')
        self.thing_arn = thing['thingArn']
        self._check_commands()
        self._check_certificate()
        _LOG.info('thing %s (%s, %s)', self.thing, self.account, self._conn.region)

    def _check_certificate(self):
        """The thing's certificate must be active: disconnect_thing() deactivates it,
        and a run killed meanwhile leaves it so."""
        principals = self._iot.list_thing_principals(thingName=self.thing)['principals']
        if len(principals) != 1:
            raise SetupError(f'thing {self.thing} has {len(principals)} certificates, not 1; '
                             f'run: python e2e_tests/provision.py --thing {self.thing}')
        self._certificate_id = principals[0].rsplit('/', 1)[-1]
        status = self._iot.describe_certificate(
            certificateId=self._certificate_id)['certificateDescription']['status']
        if status != 'ACTIVE':
            raise SetupError(
                f'the certificate of {self.thing} is {status} (a run that deactivated it was '
                f'killed?); activate it: aws iot update-certificate --certificate-id '
                f'{self._certificate_id} --new-status ACTIVE')

    def _check_commands(self):
        provision = f'python e2e_tests/provision.py --thing {self.thing}'
        for name in commands.COMMANDS:
            command_id = commands.command_id(self.thing, name)
            try:
                existing = self._iot.get_command(commandId=command_id)
            except self._iot.exceptions.ResourceNotFoundException as error:
                raise SetupError(f'IoT Command {command_id} not found; run: {provision}') \
                    from error
            if existing.get('pendingDeletion') or not commands.matches(name, existing):
                raise SetupError(
                    f'IoT Command {command_id} is not the one the tests define (changed, or '
                    f'being deleted); run: {provision}')

    def reset_thing(self):
        """Start from a clean thing: delete every shadow (named and classic) and
        cancel any queued or in-progress job execution the bridge would pick up."""
        names = self._named_shadows()
        for name in names:
            self.delete_shadow(name)
        try:
            self._data.delete_thing_shadow(thingName=self.thing)  # the classic shadow
        except self._data.exceptions.ResourceNotFoundException:
            pass
        _LOG.info('deleted %d named shadow(s) and the classic shadow', len(names))
        for job_id in self.pending_job_ids():
            self._iot.cancel_job_execution(jobId=job_id, thingName=self.thing, force=True)
            _LOG.info('cancelled pending job execution %s', job_id)

    # --- shadows ---------------------------------------------------------------
    def get_shadow(self, name):
        """The shadow document, or None if the shadow does not exist."""
        try:
            response = self._data.get_thing_shadow(thingName=self.thing, shadowName=name)
        except self._data.exceptions.ResourceNotFoundException:
            return None
        return json.loads(response['payload'].read())

    def update_shadow(self, name, state):
        self._data.update_thing_shadow(thingName=self.thing, shadowName=name,
                                       payload=json.dumps({'state': state}).encode())

    def delete_shadow(self, name):
        try:
            self._data.delete_thing_shadow(thingName=self.thing, shadowName=name)
        except self._data.exceptions.ResourceNotFoundException:
            pass

    def _named_shadows(self):
        names, token = [], None
        while True:
            kwargs = {'thingName': self.thing, 'pageSize': 100}
            if token:
                kwargs['nextToken'] = token
            response = self._data.list_named_shadows_for_thing(**kwargs)
            names += response.get('results', [])
            token = response.get('nextToken')
            if not token:
                return names

    # --- IoT Core --------------------------------------------------------------
    def publish(self, topic, payload):
        self._data.publish(topic=topic, qos=1, payload=json.dumps(payload).encode())

    def send_direct_message(self, topic, payload, confirmation):
        """Direct Messaging to the thing's MQTT client (client ID = thing name, on both
        runtimes). With confirmation, returns once the device has PUBACKed (QoS 1)."""
        self._data.send_direct_message(clientId=self._conn.thing_name, topic=topic,
                                       confirmation=confirmation,
                                       payload=json.dumps(payload).encode())

    def disconnect_thing(self, clean_session=True):
        """Disconnect the thing's MQTT connection, and keep it from reconnecting
        until allow_thing_to_connect(): its certificate is deactivated first.

        With clean_session, AWS also deletes its persistent session, so the bridge
        must subscribe again to everything; without, AWS keeps the session (its
        subscriptions, and the QoS 1 messages for them) for the bridge to resume.
        """
        self._set_certificate_status('INACTIVE')
        self.forced_disconnects += 1
        try:
            self._data.delete_connection(clientId=self.thing, cleanSession=clean_session)
        except self._data.exceptions.ResourceNotFoundException:
            _LOG.warning('%s was not connected', self.thing)
        _LOG.info('disconnected %s (clean session: %s); its certificate is inactive',
                  self.thing, clean_session)

    def allow_thing_to_connect(self):
        self._set_certificate_status('ACTIVE')
        _LOG.info('the certificate of %s is active again', self.thing)

    def _set_certificate_status(self, status):
        self._iot.update_certificate(certificateId=self._certificate_id, newStatus=status)

    # --- Commands --------------------------------------------------------------
    def run_command(self, name, timeout_sec, **values):
        """Execute the provisioned Command `name` (see helpers/commands.py) on the
        thing, with `values` for its parameters, and return the execution once
        terminal (or as last seen at the timeout)."""
        command_id = commands.command_id(self.thing, name)
        arn = f'arn:aws:iot:{self._conn.region}:{self.account}:command/{command_id}'
        extra = {'parameters': commands.typed(name, values)} if values else {}
        execution_id = self._jobs_data.start_command_execution(
            targetArn=self.thing_arn, commandArn=arn,
            executionTimeoutSeconds=COMMAND_EXECUTION_TIMEOUT_SEC, **extra)['executionId']
        self._executions.append(execution_id)
        _LOG.info('command %s -> execution %s', command_id, execution_id)
        return self._wait(lambda: self._iot.get_command_execution(
            executionId=execution_id, targetArn=self.thing_arn, includeResult=True),
            lambda e: e.get('status'), COMMAND_TERMINAL, timeout_sec)

    @staticmethod
    def command_result(execution, name='response'):
        """A string result value parsed as JSON (the bridge's result format)."""
        value = execution.get('result', {}).get(name, {}).get('S')
        return json.loads(value) if value else None

    # --- Jobs ------------------------------------------------------------------
    def pending_job_ids(self):
        ids = []
        for status in ('QUEUED', 'IN_PROGRESS'):
            summaries = self._iot.list_job_executions_for_thing(
                thingName=self.thing, status=status)['executionSummaries']
            ids += [s['jobId'] for s in summaries]
        return ids

    def run_job(self, name, document, timeout_sec, upload_urls=False):
        """Create job <TEST_PREFIX>-<name> for the thing and return its execution
        once terminal."""
        return self.wait_job(self.create_job(name, document, upload_urls), timeout_sec)

    def create_job(self, name, document, upload_urls=False):
        """Create job <TEST_PREFIX>-<name> for the thing; returns the job ID.

        With upload_urls, AWS IoT Jobs signs the document's upload placeholders
        (see upload_placeholder()) with the role provision.py made for it.
        """
        job_id = f'{TEST_PREFIX}-{name}'
        extra = {}
        if upload_urls:
            role = jobs_upload_role(self.thing)
            extra['presignedUrlConfig'] = {
                'roleArn': f'arn:aws:iam::{self.account}:role/{role}', 'expiresInSec': 3600}
        self._iot.create_job(jobId=job_id, targets=[self.thing_arn],
                             document=json.dumps(document), **extra)
        self._jobs.append(job_id)
        return job_id

    def job_execution(self, job_id):
        """The thing's execution of job_id as it is now ({} if not visible yet)."""
        try:
            return self._iot.describe_job_execution(
                jobId=job_id, thingName=self.thing)['execution']
        except self._iot.exceptions.ResourceNotFoundException:
            return {}

    def cancel_job_execution(self, job_id):
        """Cancel the thing's execution of job_id, even if it is IN_PROGRESS."""
        self._iot.cancel_job_execution(jobId=job_id, thingName=self.thing, force=True)

    def wait_job(self, job_id, timeout_sec):
        """The thing's execution of job_id, once terminal."""
        return self._wait(lambda: self._iot.describe_job_execution(
            jobId=job_id, thingName=self.thing)['execution'],
            lambda e: e.get('status'), JOB_TERMINAL, timeout_sec)

    @staticmethod
    def job_detail(execution, key):
        """A statusDetails value parsed as JSON (the bridge stringifies them)."""
        value = execution.get('statusDetails', {}).get('detailsMap', {}).get(key)
        return json.loads(value) if value else None

    # --- S3 --------------------------------------------------------------------
    def s3_bucket_region(self, bucket):
        client = self._session.client('s3')
        try:
            client.head_bucket(Bucket=bucket)
        except Exception as error:
            raise SetupError(
                f'S3 bucket {bucket} not reachable: {error}\n'
                f'It is a prerequisite of the uploader tests (see the e2e test documentation). '
                f'To create it:\n'
                f'  aws s3api create-bucket --bucket {bucket} --region {self._conn.region}'
                f'{self._location_constraint()}\n'
                f'  aws s3api put-public-access-block --bucket {bucket} '
                f'--public-access-block-configuration '
                f'BlockPublicAcls=true,IgnorePublicAcls=true,BlockPublicPolicy=true,'
                f'RestrictPublicBuckets=true') from error
        return client.get_bucket_location(Bucket=bucket)['LocationConstraint'] or 'us-east-1'

    def _location_constraint(self):
        """create-bucket needs a location constraint everywhere except us-east-1."""
        region = self._conn.region
        if region == 'us-east-1':
            return ''
        return f' --create-bucket-configuration LocationConstraint={region}'

    def _s3_client(self, region):
        if region not in self._s3:
            # SigV4 explicitly: SigV2 presigned URLs sign Content-Type, so the
            # uploader's PUT (which sets Content-Type) would get a 403.
            self._s3[region] = self._session.client(
                's3', region_name=region, config=Config(signature_version='s3v4'))
        return self._s3[region]

    def presign_put(self, bucket, region, key):
        self._s3_objects.append((bucket, region, key))
        return self._s3_client(region).generate_presigned_url(
            'put_object', Params={'Bucket': bucket, 'Key': key}, ExpiresIn=900)

    def upload_placeholder(self, bucket, region, key):
        """An AWS IoT Jobs upload URL placeholder for s3://bucket/key (cleaned up
        after the run). ${thingName} in key is filled in by AWS per robot."""
        self._s3_objects.append((bucket, region, key.replace('${thingName}', self.thing)))
        return (f'${{aws:iot:s3-presigned-url-upload:'
                f'https://s3.{region}.amazonaws.com/{bucket}/{key}}}')

    def get_object(self, bucket, region, key):
        """The object's bytes, or None if it does not exist."""
        try:
            return self._s3_client(region).get_object(Bucket=bucket, Key=key)['Body'].read()
        except self._s3_client(region).exceptions.NoSuchKey:
            return None

    # --- helpers ---------------------------------------------------------------
    @staticmethod
    def _wait(fetch, status_of, terminal, timeout_sec):
        end = time.monotonic() + timeout_sec
        last = {}
        while True:
            try:
                last = fetch()
                last.pop('ResponseMetadata', None)
            except Exception as error:  # not visible yet (eventual consistency)
                _LOG.debug('poll: %s', error)
            if status_of(last) in terminal or time.monotonic() >= end:
                return last
            # nosemgrep: arbitrary-sleep -- polling interval until terminal
            time.sleep(2)

    def cleanup(self, end_executions=None):
        """Delete the Command executions, Jobs and S3 objects this run created.

        AWS deletes only terminal executions. One the bridge never answered is
        not terminal (TIMED_OUT, $NO_RESPONSE_FROM_DEVICE), but the device may
        still end it: `end_executions(ids)` does so for those, and they are
        deleted after it. Without it they stay until AWS removes them at their
        time-to-live (about six months).
        """
        unanswered = [execution_id for execution_id in self._executions
                      if self._quietly(f'delete command execution {execution_id}',
                                       self._delete_command_execution, execution_id) is False]
        if unanswered and end_executions:
            self._quietly(f'end {len(unanswered)} unanswered command execution(s)',
                          end_executions, unanswered)
            for execution_id in unanswered:
                self._quietly(f'delete command execution {execution_id}',
                              self._delete_command_execution, execution_id)
        for job_id in self._jobs:
            self._quietly(f'delete job {job_id}', self._iot.delete_job, jobId=job_id, force=True)
        for bucket, region, key in self._s3_objects:
            self._quietly(f'delete s3://{bucket}/{key}', self._s3_client(region).delete_object,
                          Bucket=bucket, Key=key)
        self._executions.clear()
        self._jobs.clear()
        self._s3_objects.clear()

    def _delete_command_execution(self, execution_id):
        """False, instead of an error, if the execution is not terminal."""
        try:
            self._iot.delete_command_execution(executionId=execution_id,
                                               targetArn=self.thing_arn)
        except self._iot.exceptions.ValidationException as error:
            if 'terminal' not in str(error):
                raise
            return False
        return True

    @staticmethod
    def _quietly(what, fn, *args, **kwargs):
        """fn's result; a failure is logged and gives None."""
        try:
            outcome = fn(*args, **kwargs)
        except Exception as error:
            _LOG.warning('%s: FAILED (%s) — clean it up by hand', what, error)
            return None
        if outcome is False:
            _LOG.info('%s: not terminal yet', what)
        else:
            _LOG.info('%s: %s', what, outcome if isinstance(outcome, str) else 'done')
        return outcome
