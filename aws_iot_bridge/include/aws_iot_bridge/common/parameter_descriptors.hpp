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


#ifndef AWS_IOT_BRIDGE__COMMON__PARAMETER_DESCRIPTORS_HPP_
#define AWS_IOT_BRIDGE__COMMON__PARAMETER_DESCRIPTORS_HPP_

#include <string>

#include "rcl_interfaces/msg/parameter_descriptor.hpp"

namespace aws_iot_bridge
{
namespace common
{

/// The descriptor of a parameter the bridge reads once, when its node starts: it
/// takes its value from the params file or the command line, and any later set
/// (`ros2 param set`, a set_parameters call, the parameters bridge) is refused.
inline rcl_interfaces::msg::ParameterDescriptor read_at_start(const std::string & description)
{
  rcl_interfaces::msg::ParameterDescriptor descriptor;
  descriptor.description = description;
  descriptor.read_only = true;
  return descriptor;
}

}  // namespace common
}  // namespace aws_iot_bridge

#endif  // AWS_IOT_BRIDGE__COMMON__PARAMETER_DESCRIPTORS_HPP_
