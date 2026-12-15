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

# GDK's custom build (gdk component build, in this directory): makes the
# component of a ZIP of the bridge's build, the one ../scripts/package_zip.sh
# makes of the aws_iot_bridge your colcon workspace built:
#
#   colcon build
#   source install/setup.bash
#   cd greengrass && gdk component build
#
# or one package_zip.sh made earlier, e.g. on another machine:
#
#   AWS_IOT_BRIDGE_ZIP=aws_iot_bridge-<version>-<distro>-<ubuntu>-<arch>.zip gdk component build
#
# Writes, in greengrass-build/: the artifact
# artifacts/<component>/<version>/<ZIP> and recipes/recipe.yaml, for the ZIP's
# ROS distribution and architecture; from a workspace, also the ZIP's
# -dbgsym.zip.

set -euo pipefail
if [[ -n ${AWS_IOT_BRIDGE_ZIP:-} ]]; then
  zip=$(realpath -e "$AWS_IOT_BRIDGE_ZIP" 2>/dev/null) ||
    { echo "error: AWS_IOT_BRIDGE_ZIP: no file $AWS_IOT_BRIDGE_ZIP" >&2; exit 1; }
fi
cd "$(dirname "$0")"

die() {
  echo "error: $*" >&2
  exit 1
}

IFS=$'\t' read -r component version publisher < <(python3 -c '
import json
config = json.load(open("gdk-config.json"))["component"]
name = next(iter(config))
print(name, config[name]["version"], config[name]["author"], sep="\t")')

out=greengrass-build
mkdir -p "$out/artifacts/$component/$version" "$out/recipes"
if [[ -z ${AWS_IOT_BRIDGE_ZIP:-} ]]; then
  zip=$(../scripts/package_zip.sh "$out")  # its -dbgsym.zip stays in $out
fi

artifact=$(basename "$zip" .zip)
[[ $artifact =~ ^aws_iot_bridge-([^-]+)-([a-z]+)-([a-z]+)-(amd64|arm64)$ ]] ||
  die "$zip is not named like package_zip.sh names its ZIPs: aws_iot_bridge-<version>-<distro>-<ubuntu>-<arch>.zip"
# nosemgrep: unquoted-variable-expansion-in-command -- an assignment is not word-split
zip_version=${BASH_REMATCH[1]} distro=${BASH_REMATCH[2]} arch=${BASH_REMATCH[4]}
[[ $version == "$zip_version" ]] ||
  die "gdk-config.json's version ($version) is not the ZIP's ($zip_version)"
case $arch in
  amd64) gg_arch=amd64 ;;
  arm64) gg_arch=aarch64 ;;  # Greengrass's name for it
esac

if [[ -n ${AWS_IOT_BRIDGE_ZIP:-} ]]; then
  cp "$zip" "$out/artifacts/$component/$version/"
else
  mv "$zip" "$out/artifacts/$component/$version/"
fi
sed -e '/^#/d' -e "s|COMPONENT_NAME|$component|g" -e "s|COMPONENT_VERSION|$version|g" \
  -e "s|COMPONENT_PUBLISHER|$publisher|" -e "s|ROS_DISTRO|$distro|g" \
  -e "s|ARCHITECTURE|$gg_arch|" -e "s|ARTIFACT|$artifact|g" recipe.yaml >"$out/recipes/recipe.yaml"
echo "packaged $artifact as $component $version: $out/artifacts/$component/$version/$artifact.zip"
