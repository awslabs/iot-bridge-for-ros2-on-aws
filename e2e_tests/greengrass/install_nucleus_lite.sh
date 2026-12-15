#!/bin/bash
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

# Install Greengrass nucleus lite for the e2e tests' --runtime nucleus-lite, as
# the e2e thing, and start it:
#
#   sudo e2e_tests/greengrass/install_nucleus_lite.sh [CREDENTIALS_DIR]
#
# CREDENTIALS_DIR is what e2e_tests/provision.py wrote (default
# .thing-credentials/ros2-bridge-test): the thing's certificate, key and root CA,
# and nucleus_lite_config.yaml. Safe to re-run, e.g. after provisioning again.
#
# Installs the official .deb (for Ubuntu 22.04 and 24.04, Debian 12 and 13),
# after checking the downloaded release file against the SHA-256 below,
# with Lite's default limits. Components run as the user who ran sudo, so the
# bridge can read that user's workspace, and runs as the same user as the
# tests' ROS nodes. Where polkit is installed, that user may also start and
# stop greengrass-lite.target without a password, so the tests can start Lite
# for a nucleus-lite run and stop it otherwise.
#
# By hand: sudo systemctl stop|start greengrass-lite.target. The package also
# starts Lite at boot; sudo systemctl disable greengrass-lite.target stops that.
# To remove it: sudo apt purge aws-greengrass-lite (it leaves /etc/greengrass,
# /var/lib/greengrass and /etc/polkit-1/rules.d/10-aws-iot-bridge-e2e.rules).

set -euo pipefail

readonly VERSION=2.7.0
readonly ROOT_DIR=/var/lib/greengrass  # provision.py's NUCLEUS_LITE_ROOT_DIR
readonly CREDENTIALS=$ROOT_DIR/credentials  # and NUCLEUS_LITE_CREDENTIALS_DIR

die() {
  echo "error: $*" >&2
  exit 1
}

[[ $EUID -eq 0 ]] || die "run with sudo"
user=${SUDO_USER:-}
[[ -n $user && $user != root ]] || die "run with sudo from the user the bridge is to run as"
group=$(id -gn "$user")

dir=${1:-.thing-credentials/ros2-bridge-test}
for file in certificate.pem.crt private.pem.key AmazonRootCA1.pem nucleus_lite_config.yaml; do
  [[ -f $dir/$file ]] || die "$dir/$file is missing: run e2e_tests/provision.py first"
done

# The SHA-256 of each architecture's file of the v$VERSION release, as GitHub lists
# them for its assets.
case $(dpkg --print-architecture) in
  amd64) arch=x86-64 sha256=5932bcdad632b1e1bf4dab95aae766ed15f82d9acb8dcbe842fc4101fff682e6 ;;
  arm64) arch=arm64 sha256=bcf9906a697bf102e22aad6fa7ea21f4e2dc8918c70012a1bbc9e1e98c5d6e35 ;;
  armhf) arch=armv7 sha256=bbdb79985d1c19d2fb768df7f3a54526c4d1b41ed8f403ece6c88e88cb875339 ;;
  *) die "Greengrass nucleus lite has no package for $(dpkg --print-architecture)" ;;
esac

if [[ $(dpkg-query -W -f='${Version}' aws-greengrass-lite 2>/dev/null || true) != "$VERSION" ]]
then
  tmp=$(mktemp -d)
  trap 'rm -rf "$tmp"' EXIT
  url=https://github.com/aws-greengrass/aws-greengrass-lite/releases/download
  echo "downloading Greengrass nucleus lite $VERSION ($arch)"
  curl -fsSL -o "$tmp/lite.zip" "$url/v$VERSION/aws-greengrass-lite-deb-$arch.zip"
  echo "$sha256  $tmp/lite.zip" | sha256sum -c --quiet - ||
    die "the downloaded file does not have the expected SHA-256; nothing was installed"
  python3 -m zipfile -e "$tmp/lite.zip" "$tmp"
  # From a directory apt's sandbox user can read.
  chmod 755 "$tmp"
  apt-get update -q
  apt-get install -y "$tmp/aws-greengrass-lite-$VERSION-Linux.deb"
else
  echo "Greengrass nucleus lite $VERSION is installed"
fi

# Lite's daemons run as ggcore (the package creates it).
install -d -o ggcore -g ggcore -m 700 "$CREDENTIALS"
install -o ggcore -g ggcore -m 644 "$dir/certificate.pem.crt" "$dir/AmazonRootCA1.pem" \
  "$CREDENTIALS/"
install -o ggcore -g ggcore -m 600 "$dir/private.pem.key" "$CREDENTIALS/"
install -m 644 "$dir/nucleus_lite_config.yaml" /etc/greengrass/config.yaml

# The package's own config, which overrides config.yaml, has components run as
# ggcore.
package_config=/etc/greengrass/config.d/greengrass-lite.yaml
sed -i "s|posixUser: .*|posixUser: \"$user:$group\"|" "$package_config"
grep -q "posixUser: \"$user:$group\"" "$package_config" ||
  die "could not set the components' user in $package_config"

# The tests start Lite for a nucleus-lite run and stop it otherwise (it is
# connected as the same thing as a standalone bridge). This polkit rule lets the
# user do exactly that without a password: start and stop greengrass-lite.target,
# nothing else. Without polkit, the tests ask you to do it.
readonly POLKIT_RULES=/etc/polkit-1/rules.d
if [[ -d $POLKIT_RULES ]]; then
  cat >"$POLKIT_RULES/10-aws-iot-bridge-e2e.rules" <<EOF
// Written by iot-bridge-for-ros2-on-aws's e2e_tests/greengrass/install_nucleus_lite.sh:
// lets $user start and stop Greengrass nucleus lite without a password, so the
// e2e tests can switch between runtimes. Delete this file to undo it.
polkit.addRule(function (action, subject) {
  if (action.id === "org.freedesktop.systemd1.manage-units" &&
      action.lookup("unit") === "greengrass-lite.target" &&
      (action.lookup("verb") === "start" || action.lookup("verb") === "stop") &&
      subject.user === "$user") {
    return polkit.Result.YES;
  }
});
EOF
  chmod 644 "$POLKIT_RULES/10-aws-iot-bridge-e2e.rules"
  echo "$user may now start and stop greengrass-lite.target without a password"
else
  echo "no polkit here: start and stop Lite yourself (sudo systemctl start|stop" \
    "greengrass-lite.target) when the tests ask"
fi

systemctl restart greengrass-lite.target
echo "Greengrass nucleus lite is running as thing" \
  "$(sed -n 's/^ *thingName: *//p' /etc/greengrass/config.yaml); components run as $user:$group"
echo "status: systemctl status --with-dependencies greengrass-lite.target"
echo "logs:   journalctl -a -t iotcored (or -t ggipcd, -t ggdeploymentd, ...)"
