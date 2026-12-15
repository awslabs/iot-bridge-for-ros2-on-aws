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


#ifndef AWS_IOT_BRIDGE__COMMON__ROS_NAMES_HPP_
#define AWS_IOT_BRIDGE__COMMON__ROS_NAMES_HPP_

#include <string>

namespace aws_iot_bridge
{
namespace common
{

/// True if \p name is \p bridge_namespace or inside it, or is relative (a
/// relative name resolves inside the namespace of the node that uses it). The
/// cloud must not reach these: the bridge's own nodes, their parameter services,
/// and a container's load_node/unload_node could disable the bridge.
bool in_bridge_namespace(const std::string & bridge_namespace, const std::string & name);

/// True if \p name is an absolute ROS name: one or more parts, each of letters,
/// digits and underscores, each after a slash.
bool is_absolute_ros_name(const std::string & name);

}  // namespace common
}  // namespace aws_iot_bridge

#endif  // AWS_IOT_BRIDGE__COMMON__ROS_NAMES_HPP_
