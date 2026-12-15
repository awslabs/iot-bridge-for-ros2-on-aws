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

"""Create (or remove) the AWS resources of the demo.

    python demo/provision.py            # create or update; safe to re-run
    python demo/provision.py --delete   # remove what it created

Creates:

- the thing `ros2-bridge-demo`, and a certificate and key for it, attached to
  the stack's IoT policy (which lets it connect and use the bridge's topics);
  the certificate, key, root CA and a params file for the bridge go to
  .thing-credentials/ros2-bridge-demo/ (gitignored);
- the CloudFormation stack `ros2-bridge-demo` (demo/cloud-stack.yaml): the
  demo's IoT Commands, the IoT policy and its S3 bucket, into which the Job
  documents of demo/job-documents/ are copied (job-documents/<action>.json).

Ownership: the thing carries an attribute and the stack a tag marking them as
created here. The script refuses to change or delete anything without it.
--delete empties the bucket first (CloudFormation cannot delete a bucket that
holds objects). A deleted Command stays 'pending deletion' for some hours, and
none with the same ID can be created meanwhile: after --delete, wait before
provisioning again.

Your AWS credentials need IoT, CloudFormation and S3 permissions to create and
delete these resources; no IAM users or roles are created.
"""

import argparse
import logging
import os
from pathlib import Path
import sys
import time
import urllib.request

import boto3
from botocore.exceptions import ClientError
import yaml

_LOG = logging.getLogger('provision')

REPO_ROOT = Path(__file__).resolve().parent.parent
THING = 'ros2-bridge-demo'
DEMO_STACK = 'ros2-bridge-demo'
DEMO_TEMPLATE = REPO_ROOT / 'demo' / 'cloud-stack.yaml'
CREDENTIALS_DIR = REPO_ROOT / '.thing-credentials' / THING
MARKER_KEY = 'created_by'
MARKER_VALUE = 'aws_iot_bridge_demo_provision'
ROOT_CA_URL = 'https://www.amazontrust.com/repository/AmazonRootCA1.pem'
POLICY_RESOURCE = 'ThingPolicy'  # the policy's logical ID in demo/cloud-stack.yaml

# What the demo bridges.
ALLOWLISTS_FILE = REPO_ROOT / 'demo' / 'allowlists.json'
# Job documents for the demo's actions, one per action, uploaded to the bucket
# under JOB_DOCUMENTS_PREFIX (for the console's "From file").
JOB_DOCUMENTS_DIR = REPO_ROOT / 'demo' / 'job-documents'
JOB_DOCUMENTS_PREFIX = 'job-documents/'


class SetupError(RuntimeError):
    """Something in the account stops the script; the message says what."""


def _code(error):
    return error.response['Error']['Code']


def _make_private_dir(path):
    """Create `path` (and its parents) readable by its owner only; tighten it if it exists."""
    path.mkdir(mode=0o700, parents=True, exist_ok=True)
    path.chmod(0o700)


def _write_private_key(path, pem):
    """Write `pem` to `path`, readable by its owner only from the moment the file exists."""
    fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    with os.fdopen(fd, 'w') as f:
        os.fchmod(f.fileno(), 0o600)  # the mode above applies only to a new file
        f.write(pem)


def _marker_tag():
    return {'Key': MARKER_KEY, 'Value': MARKER_VALUE}


class Provisioner:
    """Creates and deletes the demo's resources in one account and region."""

    def __init__(self, session, account, region):
        self._iot = session.client('iot')
        self._cfn = session.client('cloudformation')
        self._s3 = session.client('s3')
        self._account = account
        self._region = region
        endpoint = self._iot.describe_endpoint(endpointType='iot:Data-ATS')['endpointAddress']
        self._endpoint = endpoint
        self._data = session.client('iot-data', endpoint_url=f'https://{endpoint}')
        self.policy_name = THING  # IoT policy and thing names are separate namespaces

    # --- local files ------------------------------------------------------------
    cert_file = CREDENTIALS_DIR / 'certificate.pem.crt'
    key_file = CREDENTIALS_DIR / 'private.pem.key'
    root_ca_file = CREDENTIALS_DIR / 'AmazonRootCA1.pem'
    params_file = CREDENTIALS_DIR / 'params.yaml'

    # --- create -----------------------------------------------------------------
    def provision(self):
        """Create or update everything; return the bucket's name."""
        self._ensure_thing()
        self._check_stack_ours(DEMO_STACK, required=False)
        self._remove_legacy_policy()
        _make_private_dir(CREDENTIALS_DIR)  # only once nothing can refuse
        outputs = self._deploy_stack(DEMO_STACK, DEMO_TEMPLATE)
        cert_arn = self._ensure_certificate()
        self._iot.attach_policy(policyName=self.policy_name, target=cert_arn)
        self._attach_exclusively(cert_arn)
        self._ensure_root_ca()
        self._write_params()
        self._upload_job_documents(outputs['BagBucketName'])
        return outputs['BagBucketName']

    def _upload_job_documents(self, bucket):
        """Put demo/job-documents/*.json in the bucket, as they are."""
        for path in sorted(JOB_DOCUMENTS_DIR.glob('*.json')):
            self._s3.put_object(Bucket=bucket, Key=JOB_DOCUMENTS_PREFIX + path.name,
                                Body=path.read_bytes(), ContentType='application/json')
            _LOG.info('uploaded s3://%s/%s%s', bucket, JOB_DOCUMENTS_PREFIX, path.name)

    def _ensure_thing(self):
        try:
            attributes = self._iot.describe_thing(thingName=THING).get('attributes', {})
        except ClientError as error:
            if _code(error) != 'ResourceNotFoundException':
                raise
            self._iot.create_thing(
                thingName=THING, attributePayload={'attributes': {MARKER_KEY: MARKER_VALUE}})
            _LOG.info('created thing %s', THING)
            return
        if attributes.get(MARKER_KEY) != MARKER_VALUE:
            raise SetupError(f'thing {THING} already exists and was not created by this '
                             f'script; it will not modify or delete it')
        _LOG.info('thing %s exists (ours)', THING)

    def _remove_legacy_policy(self):
        """
        Delete a policy this script created before the stack had one.

        Earlier versions created the policy themselves; CloudFormation cannot
        create one of the same name, so it goes first (the stack then creates it
        again, and the certificate is attached to that).
        """
        stack = self._stack(DEMO_STACK)
        if stack is not None:
            try:
                self._cfn.describe_stack_resource(StackName=DEMO_STACK,
                                                  LogicalResourceId=POLICY_RESOURCE)
                return  # the stack has its policy
            except ClientError as error:
                if 'does not exist' not in str(error):
                    raise
        if self._delete_policy():
            _LOG.info('removed policy %s, from before the stack had it', self.policy_name)

    def _policy_ours(self):
        arn = f'arn:aws:iot:{self._region}:{self._account}:policy/{self.policy_name}'
        return _marker_tag() in self._iot.list_tags_for_resource(resourceArn=arn).get('tags', [])

    def _principals(self):
        pages = self._iot.get_paginator('list_thing_principals').paginate(thingName=THING)
        return [p for page in pages for p in page['principals']]

    def _ensure_certificate(self):
        principals = self._principals()
        if principals:
            if not (self.cert_file.exists() and self.key_file.exists()):
                raise SetupError(
                    f'thing {THING} has a certificate but {CREDENTIALS_DIR} has no key for it '
                    f'(AWS cannot return a private key again); run with --delete, then again')
            _LOG.info('reusing certificate %s', principals[0])
            return principals[0]
        keys = self._iot.create_keys_and_certificate(setAsActive=True)
        self.cert_file.write_text(keys['certificatePem'])
        _write_private_key(self.key_file, keys['keyPair']['PrivateKey'])
        _LOG.info('created certificate %s', keys['certificateArn'])
        return keys['certificateArn']

    def _attach_exclusively(self, cert_arn):
        """
        Attach the certificate to the thing as an exclusive thing.

        It can then be used with no other thing. An existing non-exclusive
        attachment is detached first (AWS detaches asynchronously, so the attach
        is retried).
        """
        pages = self._iot.get_paginator('list_thing_principals_v2').paginate(thingName=THING)
        current = next((o for page in pages for o in page['thingPrincipalObjects']
                        if o['principal'] == cert_arn), None)
        if current and current.get('thingPrincipalType') == 'EXCLUSIVE_THING':
            return
        if current:
            self._iot.detach_thing_principal(thingName=THING, principal=cert_arn)
            _LOG.info('detached the certificate (non-exclusive) to attach it exclusively')
        deadline = time.monotonic() + 60
        while True:
            try:
                self._iot.attach_thing_principal(
                    thingName=THING, principal=cert_arn, thingPrincipalType='EXCLUSIVE_THING')
                break
            except ClientError as error:
                if time.monotonic() > deadline:
                    raise
                _LOG.info('certificate not attachable yet (%s); retrying', _code(error))
                # nosemgrep: arbitrary-sleep -- retry delay (eventual consistency)
                time.sleep(3)
        _LOG.info('attached the certificate to %s exclusively', THING)

    def _ensure_root_ca(self):
        if self.root_ca_file.exists():
            return
        # nosemgrep: dynamic-urllib-use-detected -- ROOT_CA_URL is a constant https URL
        with urllib.request.urlopen(ROOT_CA_URL, timeout=30) as response:  # nosec B310
            pem = response.read().decode()
        if not pem.startswith('-----BEGIN CERTIFICATE-----'):
            raise SetupError(f'unexpected content from {ROOT_CA_URL}')
        self.root_ca_file.write_text(pem)

    def _write_params(self):
        doc = {'/**/aws_iot_bridge/connection': {'ros__parameters': {
            'iot_endpoint': self._endpoint, 'thing_name': THING,
            'certificate_file': str(self.cert_file),
            'private_key_file': str(self.key_file),
            'root_ca_file': str(self.root_ca_file)}}}
        self.params_file.write_text(yaml.safe_dump(doc, default_flow_style=False))
        _LOG.info('wrote %s', self.params_file)

    # --- stacks -----------------------------------------------------------------
    def _stack(self, name):
        """Return the stack's description, or None if there is none."""
        try:
            return self._cfn.describe_stacks(StackName=name)['Stacks'][0]
        except ClientError as error:
            if 'does not exist' in str(error):
                return None
            raise

    def _check_stack_ours(self, name, required):
        """Raise unless the stack is ours; if `required` is False, a missing one passes."""
        stack = self._stack(name)
        if stack is None:
            if required:
                raise SetupError(f'stack {name} does not exist')
            return None
        if _marker_tag() not in stack.get('Tags', []):
            raise SetupError(f'stack {name} exists and was not created by this script; '
                             f'it will not modify or delete it')
        return stack

    def _deploy_stack(self, name, template):
        """Create or update stack `name` from `template`; return its outputs."""
        body = template.read_text()
        stack = self._check_stack_ours(name, required=False)
        if stack is not None and stack['StackStatus'] == 'ROLLBACK_COMPLETE':
            # A create that failed: it cannot be updated, only deleted.
            _LOG.info('stack %s failed to create earlier; deleting it first', name)
            self._delete_stack(name)
            stack = None
        if stack is None:
            # A failed create is rolled back but kept, so its events say why.
            self._cfn.create_stack(StackName=name, TemplateBody=body, Tags=[_marker_tag()],
                                   OnFailure='ROLLBACK')
            _LOG.info('creating stack %s ...', name)
            self._wait(name, 'stack_create_complete')
        else:
            try:
                self._cfn.update_stack(StackName=name, TemplateBody=body, Tags=[_marker_tag()])
            except ClientError as error:
                if 'No updates are to be performed' not in str(error):
                    raise
                _LOG.info('stack %s is up to date', name)
            else:
                _LOG.info('updating stack %s ...', name)
                self._wait(name, 'stack_update_complete')
        outputs = self._stack(name).get('Outputs', [])
        return {o['OutputKey']: o['OutputValue'] for o in outputs}

    def _wait(self, name, waiter):
        try:
            self._cfn.get_waiter(waiter).wait(StackName=name,
                                              WaiterConfig={'Delay': 10, 'MaxAttempts': 90})
        except Exception as error:
            events = self._cfn.describe_stack_events(StackName=name)['StackEvents']
            failed = [f"{e['LogicalResourceId']}: {e.get('ResourceStatusReason', '')}"
                      for e in events if e['ResourceStatus'].endswith('FAILED')]
            raise SetupError(f'stack {name} failed: ' + ('; '.join(failed[:5]) or str(error))) \
                from error
        _LOG.info('stack %s done', name)

    # --- shadows ----------------------------------------------------------------
    def _named_shadows(self):
        names, token = [], None
        while True:
            kwargs = {'thingName': THING, 'pageSize': 100}
            if token:
                kwargs['nextToken'] = token
            response = self._data.list_named_shadows_for_thing(**kwargs)
            names += response.get('results', [])
            token = response.get('nextToken')
            if not token:
                return names

    def _delete_shadows(self):
        """Delete the thing's shadows (deleting a thing leaves them behind)."""
        for name in self._named_shadows():
            self._data.delete_thing_shadow(thingName=THING, shadowName=name)
            _LOG.info('deleted shadow %s', name)
        try:
            self._data.delete_thing_shadow(thingName=THING)  # the classic shadow
        except ClientError as error:
            if _code(error) != 'ResourceNotFoundException':
                raise

    # --- delete -----------------------------------------------------------------
    def delete(self):
        demo = self._check_stack_ours(DEMO_STACK, required=False)
        if demo is not None:
            outputs = {o['OutputKey']: o['OutputValue'] for o in demo.get('Outputs', [])}
            if 'BagBucketName' in outputs:
                self._empty_bucket(outputs['BagBucketName'])
        try:
            attributes = self._iot.describe_thing(thingName=THING).get('attributes', {})
            thing_exists = True
        except ClientError as error:
            if _code(error) != 'ResourceNotFoundException':
                raise
            thing_exists = False
            _LOG.info('thing %s does not exist', THING)
        if thing_exists and attributes.get(MARKER_KEY) != MARKER_VALUE:
            raise SetupError(f'thing {THING} was not created by this script; '
                             f'refusing to delete it')
        if thing_exists:
            self._delete_shadows()
            # The certificates before the stack: it cannot delete a policy that is attached.
            self._delete_certificates()
        if demo is not None:
            self._delete_stack(DEMO_STACK)
        self._delete_policy()  # only one from before the stack had it is left
        if thing_exists:
            self._iot.delete_thing(thingName=THING)
            _LOG.info('deleted thing %s', THING)
        for path in (self.cert_file, self.key_file, self.root_ca_file, self.params_file):
            path.unlink(missing_ok=True)
        try:
            CREDENTIALS_DIR.rmdir()
        except OSError:
            pass  # missing, or it holds something this script did not write

    def _empty_bucket(self, bucket):
        pages = self._s3.get_paginator('list_object_versions').paginate(Bucket=bucket)
        count = 0
        for page in pages:
            keys = [{'Key': v['Key'], 'VersionId': v['VersionId']}
                    for v in page.get('Versions', []) + page.get('DeleteMarkers', [])]
            if keys:
                self._s3.delete_objects(Bucket=bucket, Delete={'Objects': keys, 'Quiet': True})
                count += len(keys)
        _LOG.info('emptied bucket %s (%d object(s))', bucket, count)

    def _delete_stack(self, name):
        self._cfn.delete_stack(StackName=name)
        _LOG.info('deleting stack %s ...', name)
        self._wait(name, 'stack_delete_complete')

    def _delete_certificates(self):
        for arn in self._principals():
            certificate_id = arn.rsplit('/', 1)[-1]
            try:
                self._iot.detach_policy(policyName=self.policy_name, target=arn)
            except ClientError as error:
                if _code(error) != 'ResourceNotFoundException':
                    raise
            self._iot.detach_thing_principal(thingName=THING, principal=arn)
            self._iot.update_certificate(certificateId=certificate_id, newStatus='INACTIVE')
            self._iot.delete_certificate(certificateId=certificate_id)
            _LOG.info('deleted certificate %s', certificate_id)

    def _delete_policy(self):
        """Delete the policy if it is there and ours; return whether it did."""
        try:
            self._iot.get_policy(policyName=self.policy_name)
            if not self._policy_ours():
                _LOG.warning('policy %s was not created by this script; left alone',
                             self.policy_name)
                return False
            pages = self._iot.get_paginator('list_targets_for_policy').paginate(
                policyName=self.policy_name)
            for page in pages:
                for target in page['targets']:
                    self._iot.detach_policy(policyName=self.policy_name, target=target)
            versions = self._iot.list_policy_versions(
                policyName=self.policy_name)['policyVersions']
            for version in versions:
                if not version['isDefaultVersion']:
                    self._iot.delete_policy_version(policyName=self.policy_name,
                                                    policyVersionId=version['versionId'])
            self._iot.delete_policy(policyName=self.policy_name)
            _LOG.info('deleted policy %s', self.policy_name)
            return True
        except ClientError as error:
            if _code(error) != 'ResourceNotFoundException':
                raise
            return False


def build(region):
    session = boto3.session.Session(region_name=region)
    if not session.region_name:
        raise SetupError('no region: pass --region or set AWS_DEFAULT_REGION')
    try:
        account = session.client('sts').get_caller_identity()['Account']
    except Exception as error:
        raise SetupError(f'no usable AWS credentials: {error}') from error
    _LOG.info('account %s, region %s', account, session.region_name)
    return Provisioner(session, account, session.region_name)


def main(argv=None):
    handler = logging.StreamHandler()  # our messages only, not botocore's
    handler.setFormatter(logging.Formatter('%(message)s'))
    _LOG.addHandler(handler)
    _LOG.setLevel(logging.INFO)
    parser = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    parser.add_argument('--region', help='AWS region (default: your AWS configuration)')
    parser.add_argument('--delete', action='store_true',
                        help='remove the stack, thing, certificate, policy, shadows and '
                        'local files this script created')
    args = parser.parse_args(argv)
    try:
        provisioner = build(args.region)
        if args.delete:
            provisioner.delete()
            return 0
        bucket = provisioner.provision()
    except SetupError as error:
        _LOG.error('error: %s', error)
        return 2
    distro = os.environ.get('ROS_DISTRO', '<distro>')
    print(f'\nBucket for rosbag uploads: {bucket}\n'
          f'Start the robot, then the bridge, each in a terminal of its own at the repository '
          f'root:\n\n'
          f'  source /opt/ros/{distro}/setup.bash\n'
          f'  ros2 launch ./demo/turtlebot4/sim_bringup.launch.py\n\n'
          f'  source /opt/ros/{distro}/setup.bash && source install/setup.bash\n'
          f'  ros2 launch aws_iot_bridge aws_iot_bridge.launch.py '
          f'params_file:={provisioner.params_file.relative_to(REPO_ROOT)} '
          f'allowlists_file:={ALLOWLISTS_FILE.relative_to(REPO_ROOT)}')
    return 0


if __name__ == '__main__':
    sys.exit(main())
