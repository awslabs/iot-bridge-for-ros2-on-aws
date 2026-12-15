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

# Packages the aws_iot_bridge your colcon workspace built, for this machine's
# architecture and the sourced ROS distribution, as a ZIP, to copy to and run
# on another machine with the same distribution and architecture (or to be a
# Greengrass component's artifact: ../greengrass/build_component.sh). It builds
# nothing:
#
#   colcon build
#   source install/setup.bash
#   scripts/package_zip.sh [output directory, default .]
#
# Writes aws_iot_bridge-<version>-<distro>-<ubuntu>-<arch>.zip (the package's
# install prefix, binaries stripped; unzipped anywhere, its
# setup_aws_iot_bridge.bash sets it up) and the binaries' debug
# information in aws_iot_bridge-...-dbgsym.zip (unzipped over the unpacked
# ZIP, gdb finds it). Prints the ZIP's path.

set -euo pipefail

die() {
  echo "error: $*" >&2
  exit 1
}

[[ -n ${ROS_DISTRO:-} ]] || die "source your workspace's install/setup.bash first"
out=${1:-.}
mkdir -p "$out"
out=$(cd "$out" && pwd)

# The workspace that built the sourced aws_iot_bridge: <workspace>/install/aws_iot_bridge.
prefix=$(ros2 pkg prefix aws_iot_bridge) || die "aws_iot_bridge is not in the sourced workspace"
version=$(sed -n 's|.*<version>\(.*\)</version>.*|\1|p' "$prefix/share/aws_iot_bridge/package.xml")
build_dir=$(dirname "$(dirname "$prefix")")/build/aws_iot_bridge
[[ -f $build_dir/CMakeCache.txt ]] || die "no colcon build of aws_iot_bridge at $build_dir"
build_type=$(sed -n 's/^CMAKE_BUILD_TYPE:STRING=//p' "$build_dir/CMakeCache.txt")
case $build_type in
  RelWithDebInfo | Release | MinSizeRel) ;;
  *) echo "warning: aws_iot_bridge was built with CMAKE_BUILD_TYPE '$build_type': not" \
    "optimised (a plain colcon build makes a RelWithDebInfo one)" >&2 ;;
esac

arch=$(dpkg --print-architecture)
case $arch in
  amd64 | arm64) ;;
  *) die "unsupported architecture $arch" ;;
esac
name="aws_iot_bridge-$version-$ROS_DISTRO-$(. /etc/os-release && echo "$VERSION_CODENAME")-$arch"

# What the last install wrote (no leftovers of older ones), plus the setup
# scripts colcon writes itself; not the PowerShell and zsh ones.
staging=$(mktemp -d)
trap 'rm -rf "$staging"' EXIT
files=$staging/files
cmake --install "$build_dir" --prefix "$files" >/dev/null
for file in share/aws_iot_bridge/package.sh share/aws_iot_bridge/package.bash \
  share/aws_iot_bridge/hook share/colcon-core; do
  mkdir -p "$files/$(dirname "$file")"
  cp -rL "$prefix/$file" "$files/$(dirname "$file")/"
done
find "$files" \( -name '*.ps1' -o -name '*.zsh' -o -name __pycache__ \) -prune -exec rm -rf {} +
# colcon's setup scripts hold the build machine's path unless these prefixes
# are set. Not named setup.bash, so the ZIP can't overwrite a ROS or colcon
# one (/opt/ros/<distro>/setup.bash) wherever it is unzipped.
cat >"$files/setup_aws_iot_bridge.bash" <<'EOF'
# Sets up the aws_iot_bridge this file is in; source /opt/ros/<distro>/setup.bash first.
COLCON_CURRENT_PREFIX=$(builtin cd "$(dirname "${BASH_SOURCE[0]}")" > /dev/null && pwd)
AMENT_CURRENT_PREFIX=$COLCON_CURRENT_PREFIX
. "$COLCON_CURRENT_PREFIX/share/aws_iot_bridge/package.sh"
unset COLCON_CURRENT_PREFIX AMENT_CURRENT_PREFIX
EOF

# Each binary's debug information goes to .debug/<name>.debug next to it (where
# gdb looks), and the binary is stripped and linked to it.
for binary in lib/libaws_iot_bridge.so lib/aws_iot_bridge/aws_iot_bridge; do
  debug=$staging/dbgsym/$(dirname "$binary")/.debug/$(basename "$binary").debug
  mkdir -p "$(dirname "$debug")"
  objcopy --only-keep-debug "$files/$binary" "$debug"
  strip --strip-debug --strip-unneeded "$files/$binary"
  objcopy --add-gnu-debuglink="$debug" "$files/$binary"
done

rm -f "$out/$name.zip" "$out/$name-dbgsym.zip"
(cd "$files" && zip -qr -X "$out/$name.zip" .)
(cd "$staging/dbgsym" && zip -qr -X "$out/$name-dbgsym.zip" .)
echo "packaged $prefix ($build_type): $out/$name.zip" >&2
echo "$out/$name.zip"
