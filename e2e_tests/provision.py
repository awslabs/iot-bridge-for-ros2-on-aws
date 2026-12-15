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

"""Create (or remove) the AWS resources the end-to-end tests need.

    python e2e_tests/provision.py                 # create; safe to re-run
    python e2e_tests/provision.py --delete        # remove what it created
    python e2e_tests/provision.py --delete --delete-bucket

Creates a thing, a certificate and key, an IoT policy that lets the thing and the
test observer connect and use the bridge's topics, the IoT Commands the tests run
(helpers/commands.py), and the S3 bucket for the uploader tests, then writes a
params file for the tests. For the tests' --runtime nucleus-lite it also creates
a second policy (what Greengrass Lite itself does), a thing group holding the
thing (the deployments' target), and an IAM role for Lite's token exchange
service (reading the bucket's objects) with its IoT role alias, and writes a
Greengrass Lite config (e2e_tests/greengrass/install_nucleus_lite.sh installs it). Your AWS
credentials need the permissions the end-to-end test documentation lists for this script.

Ownership: the thing carries an attribute marking it as created here, and the
bucket, the Commands, the thing group, the role and the role alias carry a tag.
--delete refuses anything without the marker, so it cannot remove anything you
made by hand.

A deleted Command stays 'pending deletion' for a while, and one with the same ID
cannot be created until it is gone: after --delete, wait before provisioning the
same thing again.
"""

import argparse
import json
import logging
import os
from pathlib import Path
import sys
import time
import urllib.request

import boto3
from botocore.exceptions import ClientError
import yaml

from helpers import commands
from helpers.settings import (CREDENTIALS_ROOT, DEFAULT_BUCKET, DEFAULT_OBSERVER, DEFAULT_THING,
                              MARKER_KEY, MARKER_VALUE, jobs_upload_role)
from helpers.util import SetupError

_LOG = logging.getLogger('provision')

ROOT_CA_URL = 'https://www.amazontrust.com/repository/AmazonRootCA1.pem'
MAX_POLICY_VERSIONS = 5  # AWS IoT limit
# Where install_nucleus_lite.sh puts Greengrass Lite's state and the thing's credentials.
NUCLEUS_LITE_ROOT_DIR = '/var/lib/greengrass'
NUCLEUS_LITE_CREDENTIALS_DIR = '/var/lib/greengrass/credentials'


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


# Resolves to the connecting thing's name in an IoT policy.
THING_NAME_VARIABLE = '${iot:Connection.Thing.ThingName}'


def bridge_topics():
    """
    Return the topic patterns of the bridge's reserved topics, for its IoT policy.

    They are the thing's named shadows, its Jobs and its Commands. Through the
    thing name policy variable each thing reaches only its own (which needs the
    client ID to equal the thing name, or the certificate attached to the thing
    exclusively).
    """
    thing = THING_NAME_VARIABLE
    return [f'$aws/things/{thing}/shadow/name/*', f'$aws/things/{thing}/jobs/*',
            f'$aws/commands/things/{thing}/*']


class Provisioner:

    def __init__(self, iot, s3, greengrass, iam, account, region, thing, bucket, observer,
                 directory):
        self._iot = iot
        self._s3 = s3
        self._greengrass = greengrass
        self._iam = iam
        self._account = account
        self._region = region
        self.thing = thing
        self.bucket = bucket
        self._observer = observer
        self._dir = Path(directory)
        self.policy_name = thing  # IoT policy and thing names are separate namespaces
        self.greengrass_policy_name = f'{thing}-greengrass'
        # Greengrass Lite's token exchange role and its role alias (one name: separate namespaces).
        self.token_exchange_name = f'{thing}-greengrass'
        self.jobs_upload_role_name = jobs_upload_role(thing)
        self.thing_group = thing  # the Greengrass deployments' target

    # --- local files ------------------------------------------------------------
    @property
    def cert_file(self):
        return self._dir / 'certificate.pem.crt'

    @property
    def key_file(self):
        return self._dir / 'private.pem.key'

    @property
    def root_ca_file(self):
        return self._dir / 'AmazonRootCA1.pem'

    @property
    def params_file(self):
        return self._dir / 'params.yaml'

    @property
    def nucleus_lite_config_file(self):
        return self._dir / 'nucleus_lite_config.yaml'

    def _policies(self):
        return {self.policy_name: self._policy_document(),
                self.greengrass_policy_name: self._greengrass_policy_document()}

    # --- create -----------------------------------------------------------------
    def provision(self):
        self._ensure_thing()
        for name, document in self._policies().items():
            self._ensure_policy(name, document)
        _make_private_dir(self._dir)  # only once nothing can refuse the run
        cert_arn = self._ensure_certificate()
        for name in self._policies():
            self._iot.attach_policy(policyName=name, target=cert_arn)
        self._attach_exclusively(cert_arn)
        self._ensure_root_ca()
        self._ensure_commands()
        self._ensure_bucket()
        self._ensure_token_exchange_role()
        self._ensure_jobs_upload_role()
        self._ensure_thing_group()
        endpoint = self._iot.describe_endpoint(endpointType='iot:Data-ATS')['endpointAddress']
        self._write_params(endpoint)
        self._write_nucleus_lite_config(endpoint)

    def _ensure_thing(self):
        try:
            attributes = self._iot.describe_thing(thingName=self.thing).get('attributes', {})
        except ClientError as error:
            if _code(error) != 'ResourceNotFoundException':
                raise
            self._iot.create_thing(
                thingName=self.thing, attributePayload={'attributes': {MARKER_KEY: MARKER_VALUE}})
            _LOG.info('created thing %s', self.thing)
            return
        if attributes.get(MARKER_KEY) != MARKER_VALUE:
            raise SetupError(
                f'thing {self.thing} already exists and was not created by this script; '
                f'choose another --thing (this script will not modify or delete it)')
        _LOG.info('thing %s exists (ours)', self.thing)

    def _policy_document(self):
        """
        Return the policy: the thing's reserved topics and the e2e tests' topics.

        The e2e topics are helpers/areas.py's, under telemetry/<thing>/e2e/ (from
        ROS) and cmd/<thing>/e2e/ (to ROS). The policy serves the bridge and the
        observer, which uses the same certificate under its own client ID (the exclusive
        attachment makes the thing name variable resolve for it too).
        """
        arn = f'arn:aws:iot:{self._region}:{self._account}'
        topics = bridge_topics() + [
            f'telemetry/{THING_NAME_VARIABLE}/e2e/*', f'cmd/{THING_NAME_VARIABLE}/e2e/*']
        return {'Version': '2012-10-17', 'Statement': [
            {'Effect': 'Allow', 'Action': 'iot:Connect',
             'Resource': [f'{arn}:client/{THING_NAME_VARIABLE}',
                          f'{arn}:client/{self._observer}']},
            {'Effect': 'Allow', 'Action': ['iot:Publish', 'iot:Receive'],
             'Resource': [f'{arn}:topic/{t}' for t in topics]},
            {'Effect': 'Allow', 'Action': 'iot:Subscribe',
             'Resource': [f'{arn}:topicfilter/{t}' for t in topics]},
        ]}

    def _greengrass_policy_document(self):
        """
        Return the policy for what Greengrass Lite itself does beyond the bridge's policy.

        Lite connects with the thing name as its client ID, and its deployment
        Jobs (namespace aws-gg-deployment) are under the bridge policy's
        $aws/things/<thing>/jobs/*; it also publishes the device's health
        (fleet status). The greengrass: actions are a core device's data plane
        (AWS's minimal policy for core devices). Its token exchange service gets
        AWS credentials (to download the component's artifact from S3) through
        the role alias.
        """
        arn = f'arn:aws:iot:{self._region}:{self._account}'
        health = f'$aws/things/{THING_NAME_VARIABLE}/greengrassv2/health/json'
        components = f'arn:aws:greengrass:{self._region}:{self._account}:components:*'
        return {'Version': '2012-10-17', 'Statement': [
            {'Effect': 'Allow', 'Action': 'iot:Publish', 'Resource': [f'{arn}:topic/{health}']},
            {'Effect': 'Allow', 'Action': 'iot:AssumeRoleWithCertificate',
             'Resource': [f'{arn}:rolealias/{self.token_exchange_name}']},
            {'Effect': 'Allow', 'Action': 'greengrass:ListThingGroupsForCoreDevice',
             'Resource': [f'{arn}:thing/{THING_NAME_VARIABLE}']},
            {'Effect': 'Allow', 'Action': 'greengrass:GetComponentVersionArtifact',
             'Resource': [components]},
            {'Effect': 'Allow',
             'Action': ['greengrass:ResolveComponentCandidates',
                        'greengrass:GetDeploymentConfiguration'],
             'Resource': ['*']},
        ]}

    def _ensure_policy(self, name, wanted):
        try:
            current = self._iot.get_policy(policyName=name)
        except ClientError as error:
            if _code(error) != 'ResourceNotFoundException':
                raise
            self._iot.create_policy(policyName=name, policyDocument=json.dumps(wanted))
            _LOG.info('created policy %s', name)
            return
        if json.loads(current['policyDocument']) == wanted:
            _LOG.info('policy %s is up to date', name)
            return
        versions = self._iot.list_policy_versions(policyName=name)['policyVersions']
        if len(versions) >= MAX_POLICY_VERSIONS:
            oldest = min((v for v in versions if not v['isDefaultVersion']),
                         key=lambda v: v['createDate'])
            self._iot.delete_policy_version(policyName=name, policyVersionId=oldest['versionId'])
        self._iot.create_policy_version(policyName=name,
                                        policyDocument=json.dumps(wanted), setAsDefault=True)
        _LOG.info('updated policy %s to a new version', name)

    def _principals(self):
        pages = self._iot.get_paginator('list_thing_principals').paginate(thingName=self.thing)
        return [p for page in pages for p in page['principals']]

    def _ensure_certificate(self):
        principals = self._principals()
        if principals:
            if not (self.cert_file.exists() and self.key_file.exists()):
                raise SetupError(
                    f'thing {self.thing} has a certificate but {self._dir} has no key for it '
                    f'(AWS cannot return the private key again); run with --delete, then again')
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
        pages = self._iot.get_paginator('list_thing_principals_v2').paginate(thingName=self.thing)
        current = next((o for page in pages for o in page['thingPrincipalObjects']
                        if o['principal'] == cert_arn), None)
        if current and current.get('thingPrincipalType') == 'EXCLUSIVE_THING':
            return
        if current:
            self._iot.detach_thing_principal(thingName=self.thing, principal=cert_arn)
            _LOG.info('detached the certificate (non-exclusive) to attach it exclusively')
        deadline = time.monotonic() + 60
        while True:
            try:
                self._iot.attach_thing_principal(
                    thingName=self.thing, principal=cert_arn,
                    thingPrincipalType='EXCLUSIVE_THING')
                break
            except ClientError as error:
                if time.monotonic() > deadline:
                    raise
                _LOG.info('certificate not attachable yet (%s); retrying', _code(error))
                # nosemgrep: arbitrary-sleep -- retry delay (eventual consistency)
                time.sleep(3)
        _LOG.info('attached the certificate to %s exclusively', self.thing)

    def _ensure_root_ca(self):
        if self.root_ca_file.exists():
            return
        # nosemgrep: dynamic-urllib-use-detected -- ROOT_CA_URL is a constant https URL
        with urllib.request.urlopen(ROOT_CA_URL, timeout=30) as response:  # nosec B310
            pem = response.read().decode()
        if not pem.startswith('-----BEGIN CERTIFICATE-----'):
            raise SetupError(f'unexpected content from {ROOT_CA_URL}')
        self.root_ca_file.write_text(pem)

    def _get_command(self, command_id):
        try:
            return self._iot.get_command(commandId=command_id)
        except ClientError as error:
            if _code(error) != 'ResourceNotFoundException':
                raise
            return None

    def _ours(self, arn):
        tags = self._iot.list_tags_for_resource(resourceArn=arn).get('tags', [])
        return {'Key': MARKER_KEY, 'Value': MARKER_VALUE} in tags

    def _ensure_commands(self):
        for name in commands.COMMANDS:
            command_id = commands.command_id(self.thing, name)
            existing = self._get_command(command_id)
            if existing is None:
                self._iot.create_command(
                    commandId=command_id, namespace='AWS-IoT',
                    tags=[{'Key': MARKER_KEY, 'Value': MARKER_VALUE}],
                    **commands.create_request(name))
                _LOG.info('created command %s', command_id)
                continue
            if existing.get('pendingDeletion'):
                raise SetupError(f'command {command_id} is still being deleted; try again later')
            if not self._ours(existing['commandArn']):
                raise SetupError(f'command {command_id} exists and was not created by this '
                                 f'script; choose another --thing')
            if not commands.matches(name, existing):
                # A Command's payload cannot be changed.
                raise SetupError(f'command {command_id} differs from helpers/commands.py; '
                                 f'run with --delete, wait until it is gone, then again')
            _LOG.info('command %s exists (ours, up to date)', command_id)

    def _delete_commands(self):
        for name in commands.COMMANDS:
            command_id = commands.command_id(self.thing, name)
            existing = self._get_command(command_id)
            if existing is None or existing.get('pendingDeletion'):
                continue
            if not self._ours(existing['commandArn']):
                _LOG.warning('command %s was not created by this script; left alone', command_id)
                continue
            self._iot.delete_command(commandId=command_id)
            _LOG.info('deleted command %s', command_id)

    def _ensure_bucket(self):
        try:
            self._s3.head_bucket(Bucket=self.bucket)
            _LOG.info('bucket %s exists (left unchanged)', self.bucket)
            return
        except ClientError as error:
            if _code(error) not in ('404', 'NoSuchBucket', 'NotFound'):
                raise SetupError(f'cannot use bucket {self.bucket}: {error}') from error
        args = {'Bucket': self.bucket}
        if self._region != 'us-east-1':
            args['CreateBucketConfiguration'] = {'LocationConstraint': self._region}
        self._s3.create_bucket(**args)
        self._s3.put_public_access_block(Bucket=self.bucket, PublicAccessBlockConfiguration={
            'BlockPublicAcls': True, 'IgnorePublicAcls': True,
            'BlockPublicPolicy': True, 'RestrictPublicBuckets': True})
        self._s3.put_bucket_tagging(Bucket=self.bucket, Tagging={
            'TagSet': [{'Key': MARKER_KEY, 'Value': MARKER_VALUE}]})
        _LOG.info('created bucket %s', self.bucket)

    def _ensure_token_exchange_role(self):
        """
        Create the role Greengrass Lite's token exchange service assumes, and its role alias.

        The role may only read the bucket's objects: Lite downloads the
        component's artifact with these credentials.
        """
        name = self.token_exchange_name
        # Only the IoT credential provider, and only through this role alias
        # (AWS IoT Core's confused deputy prevention for the credential provider).
        trust = {'Version': '2012-10-17', 'Statement': [{
            'Effect': 'Allow', 'Principal': {'Service': 'credentials.iot.amazonaws.com'},
            'Action': 'sts:AssumeRole',
            'Condition': {
                'StringEquals': {'aws:SourceAccount': self._account},
                'ArnLike': {'aws:SourceArn':
                            f'arn:aws:iot:{self._region}:{self._account}:rolealias/{name}'}}}]}
        access = {'Version': '2012-10-17', 'Statement': [{
            'Effect': 'Allow', 'Action': 's3:GetObject',
            'Resource': f'arn:aws:s3:::{self.bucket}/*'}]}
        marker = {'Key': MARKER_KEY, 'Value': MARKER_VALUE}
        role_arn = self._ensure_role(
            name, trust, 'artifacts', access,
            'Greengrass token exchange role of the aws_iot_bridge e2e tests')
        try:
            alias = self._iot.describe_role_alias(roleAlias=name)['roleAliasDescription']
        except self._iot.exceptions.ResourceNotFoundException:
            deadline = time.monotonic() + 60
            while True:  # a new role takes a few seconds to be usable
                try:
                    self._iot.create_role_alias(roleAlias=name, roleArn=role_arn, tags=[marker])
                    break
                except self._iot.exceptions.InvalidRequestException:
                    if time.monotonic() > deadline:
                        raise
                    # nosemgrep: arbitrary-sleep -- retry delay (IAM propagation)
                    time.sleep(3)
            _LOG.info('created role alias %s', name)
            return
        if not self._ours(alias['roleAliasArn']):
            raise SetupError(f'role alias {name} exists and was not created by this script; '
                             f'choose another --thing')
        if alias['roleArn'] != role_arn:
            self._iot.update_role_alias(roleAlias=name, roleArn=role_arn)
        _LOG.info('role alias %s exists (ours)', name)

    def _ensure_jobs_upload_role(self):
        """
        Create the role AWS IoT Jobs assumes to sign the upload URLs of Job documents.

        The tests' Jobs upload action results with it (result_s3_presigned_url),
        so it may only put objects under the bucket's e2e/ prefix, and check the
        bucket (Jobs checks it with HeadBucket, i.e. s3:ListBucket, at CreateJob).
        """
        trust = {'Version': '2012-10-17', 'Statement': [{
            'Effect': 'Allow', 'Principal': {'Service': 'iot.amazonaws.com'},
            'Action': 'sts:AssumeRole',
            'Condition': {
                'StringEquals': {'aws:SourceAccount': self._account},
                'ArnLike': {'aws:SourceArn': f'arn:aws:iot:*:{self._account}:job/*'}}}]}
        access = {'Version': '2012-10-17', 'Statement': [
            {'Effect': 'Allow', 'Action': 's3:PutObject',
             'Resource': f'arn:aws:s3:::{self.bucket}/e2e/*'},
            {'Effect': 'Allow', 'Action': 's3:ListBucket',
             'Resource': f'arn:aws:s3:::{self.bucket}'}]}
        self._ensure_role(self.jobs_upload_role_name, trust, 'results', access,
                          'AWS IoT Jobs upload URL role of the aws_iot_bridge e2e tests')

    def _ensure_role(self, name, trust, policy_name, access, description):
        """Create IAM role \\p name (or update ours) with \\p trust and one inline
        policy; returns its ARN."""
        marker = {'Key': MARKER_KEY, 'Value': MARKER_VALUE}
        try:
            role_arn = self._iam.get_role(RoleName=name)['Role']['Arn']
        except self._iam.exceptions.NoSuchEntityException:
            role_arn = self._iam.create_role(
                RoleName=name, AssumeRolePolicyDocument=json.dumps(trust),
                Description=description, Tags=[marker])['Role']['Arn']
            _LOG.info('created IAM role %s', name)
        else:
            if marker not in self._iam.list_role_tags(RoleName=name)['Tags']:
                raise SetupError(f'IAM role {name} exists and was not created by this script; '
                                 f'choose another --thing')
            self._iam.update_assume_role_policy(RoleName=name, PolicyDocument=json.dumps(trust))
            _LOG.info('IAM role %s exists (ours)', name)
        self._iam.put_role_policy(RoleName=name, PolicyName=policy_name,
                                  PolicyDocument=json.dumps(access))
        return role_arn

    def _ensure_thing_group(self):
        try:
            group_arn = self._iot.describe_thing_group(
                thingGroupName=self.thing_group)['thingGroupArn']
        except self._iot.exceptions.ResourceNotFoundException:
            self._iot.create_thing_group(thingGroupName=self.thing_group,
                                         tags=[{'Key': MARKER_KEY, 'Value': MARKER_VALUE}])
            _LOG.info('created thing group %s', self.thing_group)
        else:
            if not self._ours(group_arn):
                raise SetupError(f'thing group {self.thing_group} exists and was not created by '
                                 f'this script; choose another --thing')
            _LOG.info('thing group %s exists (ours)', self.thing_group)
        self._iot.add_thing_to_thing_group(thingGroupName=self.thing_group, thingName=self.thing)

    def _write_params(self, endpoint):
        doc = {'/**/aws_iot_bridge/connection': {'ros__parameters': {
            'iot_endpoint': endpoint, 'thing_name': self.thing,
            'certificate_file': str(self.cert_file.resolve()),
            'private_key_file': str(self.key_file.resolve()),
            'root_ca_file': str(self.root_ca_file.resolve())}}}
        self.params_file.write_text(yaml.safe_dump(doc, default_flow_style=False))
        _LOG.info('wrote %s', self.params_file)

    def _write_nucleus_lite_config(self, endpoint):
        """
        Write the Greengrass Lite config for this thing.

        The certificate, key and root CA are where install_nucleus_lite.sh
        copies them. The user components run as belongs to the machine, so the
        install script sets it.
        """
        credentials = Path(NUCLEUS_LITE_CREDENTIALS_DIR)
        credentials_endpoint = self._iot.describe_endpoint(
            endpointType='iot:CredentialProvider')['endpointAddress']
        doc = {
            'system': {
                'certificateFilePath': str(credentials / self.cert_file.name),
                'privateKeyPath': str(credentials / self.key_file.name),
                'rootCaPath': str(credentials / self.root_ca_file.name),
                'rootPath': NUCLEUS_LITE_ROOT_DIR,
                'thingName': self.thing},
            'services': {'aws.greengrass.NucleusLite': {
                'componentType': 'NUCLEUS',
                'configuration': {
                    'awsRegion': self._region,
                    'iotDataEndpoint': endpoint,
                    'iotCredEndpoint': credentials_endpoint,
                    'iotRoleAlias': self.token_exchange_name}}}}
        self.nucleus_lite_config_file.write_text(yaml.safe_dump(doc, default_flow_style=False))
        _LOG.info('wrote %s', self.nucleus_lite_config_file)

    # --- delete -----------------------------------------------------------------
    def delete(self, delete_bucket=False):
        try:
            attributes = self._iot.describe_thing(thingName=self.thing).get('attributes', {})
        except ClientError as error:
            if _code(error) != 'ResourceNotFoundException':
                raise
            _LOG.info('thing %s does not exist', self.thing)
        else:
            if attributes.get(MARKER_KEY) != MARKER_VALUE:
                raise SetupError(f'thing {self.thing} was not created by this script; '
                                 f'refusing to delete it')
            self._delete_certificates()
            for name in self._policies():
                self._delete_policy(name)
            self._delete_commands()
            self._delete_thing_group()
            self._delete_core_device()
            self._iot.delete_thing(thingName=self.thing)
            _LOG.info('deleted thing %s', self.thing)
        for path in (self.cert_file, self.key_file, self.root_ca_file, self.params_file,
                     self.nucleus_lite_config_file):
            path.unlink(missing_ok=True)
        try:
            self._dir.rmdir()
        except OSError:
            pass  # not empty: it holds something this script did not write
        self._delete_token_exchange_role()
        self._delete_role(self.jobs_upload_role_name)
        if delete_bucket:
            self._delete_bucket()

    def _delete_certificates(self):
        for arn in self._principals():
            certificate_id = arn.rsplit('/', 1)[-1]
            for name in self._policies():
                try:
                    self._iot.detach_policy(policyName=name, target=arn)
                except ClientError as error:
                    if _code(error) != 'ResourceNotFoundException':
                        raise
            self._iot.detach_thing_principal(thingName=self.thing, principal=arn)
            self._iot.update_certificate(certificateId=certificate_id, newStatus='INACTIVE')
            self._iot.delete_certificate(certificateId=certificate_id)
            _LOG.info('deleted certificate %s', certificate_id)

    def _delete_policy(self, name):
        try:
            pages = self._iot.get_paginator('list_targets_for_policy').paginate(policyName=name)
            for page in pages:
                for target in page['targets']:
                    self._iot.detach_policy(policyName=name, target=target)
            versions = self._iot.list_policy_versions(policyName=name)['policyVersions']
            for version in versions:
                if not version['isDefaultVersion']:
                    self._iot.delete_policy_version(policyName=name,
                                                    policyVersionId=version['versionId'])
            self._iot.delete_policy(policyName=name)
            _LOG.info('deleted policy %s', name)
        except ClientError as error:
            if _code(error) != 'ResourceNotFoundException':
                raise

    def _delete_thing_group(self):
        """The thing group, and the Greengrass deployments to it."""
        try:
            group_arn = self._iot.describe_thing_group(
                thingGroupName=self.thing_group)['thingGroupArn']
        except self._iot.exceptions.ResourceNotFoundException:
            return
        if not self._ours(group_arn):
            _LOG.warning('thing group %s was not created by this script; left alone',
                         self.thing_group)
            return
        pages = self._greengrass.get_paginator('list_deployments').paginate(
            targetArn=group_arn, historyFilter='ALL')
        for deployment in [d for page in pages for d in page['deployments']]:
            if deployment['deploymentStatus'] == 'ACTIVE':
                self._greengrass.cancel_deployment(deploymentId=deployment['deploymentId'])
            self._greengrass.delete_deployment(deploymentId=deployment['deploymentId'])
        self._iot.delete_thing_group(thingGroupName=self.thing_group)
        _LOG.info('deleted thing group %s and its deployments', self.thing_group)

    def _delete_token_exchange_role(self):
        name = self.token_exchange_name
        try:
            alias = self._iot.describe_role_alias(roleAlias=name)['roleAliasDescription']
        except self._iot.exceptions.ResourceNotFoundException:
            pass
        else:
            if self._ours(alias['roleAliasArn']):
                self._iot.delete_role_alias(roleAlias=name)
                _LOG.info('deleted role alias %s', name)
            else:
                _LOG.warning('role alias %s was not created by this script; left alone', name)
        self._delete_role(name)

    def _delete_role(self, name):
        try:
            tags = self._iam.list_role_tags(RoleName=name)['Tags']
        except self._iam.exceptions.NoSuchEntityException:
            return
        if {'Key': MARKER_KEY, 'Value': MARKER_VALUE} not in tags:
            _LOG.warning('IAM role %s was not created by this script; left alone', name)
            return
        for policy in self._iam.list_role_policies(RoleName=name)['PolicyNames']:
            self._iam.delete_role_policy(RoleName=name, PolicyName=policy)
        self._iam.delete_role(RoleName=name)
        _LOG.info('deleted IAM role %s', name)

    def _delete_core_device(self):
        """Delete the thing's Greengrass core device: Greengrass nucleus lite registers
        the thing as one when it first runs (--runtime nucleus-lite)."""
        try:
            self._greengrass.delete_core_device(coreDeviceThingName=self.thing)
            _LOG.info('deleted Greengrass core device %s', self.thing)
        except self._greengrass.exceptions.ResourceNotFoundException:
            pass

    def _delete_bucket(self):
        try:
            tags = self._s3.get_bucket_tagging(Bucket=self.bucket)['TagSet']
        except ClientError as error:
            if _code(error) in ('NoSuchBucket', '404'):
                _LOG.info('bucket %s does not exist', self.bucket)
                return
            tags = []  # NoSuchTagSet: not ours
        if {'Key': MARKER_KEY, 'Value': MARKER_VALUE} not in tags:
            raise SetupError(f'bucket {self.bucket} was not created by this script; '
                             f'refusing to delete it')
        try:
            self._s3.delete_bucket(Bucket=self.bucket)
        except ClientError as error:
            if _code(error) == 'BucketNotEmpty':
                raise SetupError(f'bucket {self.bucket} is not empty; empty it first') from error
            raise
        _LOG.info('deleted bucket %s', self.bucket)


def build(args):
    session = boto3.session.Session(region_name=args.region)
    region = session.region_name
    if not region:
        raise SetupError('no region: pass --region or set AWS_DEFAULT_REGION')
    try:
        account = session.client('sts').get_caller_identity()['Account']
    except Exception as error:
        raise SetupError(f'no usable AWS credentials: {error}') from error
    directory = Path(args.credentials_dir) if args.credentials_dir \
        else CREDENTIALS_ROOT / args.thing
    return Provisioner(session.client('iot'), session.client('s3', region_name=region),
                       session.client('greengrassv2'), session.client('iam'),
                       account, region, args.thing,
                       args.bucket or DEFAULT_BUCKET.format(account=account),
                       args.observer, directory)


def parse_args(argv):
    parser = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    parser.add_argument('--thing', default=DEFAULT_THING, help='thing name (default %(default)s)')
    parser.add_argument('--bucket', help='S3 bucket (default '
                        f'{DEFAULT_BUCKET.format(account="<account>")})')
    parser.add_argument('--observer', default=DEFAULT_OBSERVER,
                        help='MQTT client ID of the cloud-side observer (default %(default)s)')
    parser.add_argument('--region', help='AWS region (default: your AWS configuration)')
    parser.add_argument('--credentials-dir',
                        help='where the certificate, key and params.yaml go '
                        '(default .thing-credentials/<thing>/, gitignored)')
    parser.add_argument('--delete', action='store_true',
                        help='remove the thing, certificate, policies, Commands, Greengrass '
                        'core device and local files')
    parser.add_argument('--delete-bucket', action='store_true',
                        help='with --delete: also remove the bucket (must be empty)')
    args = parser.parse_args(argv)
    if args.delete_bucket and not args.delete:
        parser.error('--delete-bucket needs --delete')
    return args


def main(argv=None):
    handler = logging.StreamHandler()  # our messages only, not botocore's INFO chatter
    handler.setFormatter(logging.Formatter('%(message)s'))
    _LOG.addHandler(handler)
    _LOG.setLevel(logging.INFO)
    args = parse_args(argv)
    try:
        provisioner = build(args)
        if args.delete:
            provisioner.delete(args.delete_bucket)
            return 0
        provisioner.provision()
    except SetupError as error:
        _LOG.error('error: %s', error)
        return 2
    extra = ''
    if args.bucket:
        extra += f' --bucket {args.bucket}'
    if args.observer != DEFAULT_OBSERVER:
        extra += f' --observer {args.observer}'
    print(f'\nRun the tests with:\n  python -m pytest e2e_tests '
          f'--params {provisioner.params_file}{extra}')
    return 0


if __name__ == '__main__':
    sys.exit(main())
