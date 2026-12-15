// Copyright 2026 Amazon.com, Inc. or its affiliates. All Rights Reserved.
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

#ifndef AWS_IOT_BRIDGE__NODE_NAMES_HPP_
#define AWS_IOT_BRIDGE__NODE_NAMES_HPP_

namespace aws_iot_bridge
{

/// Default namespace for every node in this package, so ROS tools and log tags
/// show `/aws_iot_bridge/<node>` / `[aws_iot_bridge.<node>]`, and one
/// `--log-level aws_iot_bridge:=<level>` covers the whole package. A default
/// only: a launch-file namespace (nests under PushRosNamespace) or an
/// `-r __ns:=` remap (replaces it) overrides it.
constexpr const char kNodeNamespace[] = "aws_iot_bridge";

}  // namespace aws_iot_bridge

#endif  // AWS_IOT_BRIDGE__NODE_NAMES_HPP_
