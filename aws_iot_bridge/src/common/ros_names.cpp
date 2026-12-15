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


#include "aws_iot_bridge/common/ros_names.hpp"

#include <regex>
#include <string>

namespace aws_iot_bridge
{
namespace common
{

bool in_bridge_namespace(const std::string & bridge_namespace, const std::string & name)
{
  return name.empty() || name[0] != '/' || name == bridge_namespace ||
         name.rfind(bridge_namespace + "/", 0) == 0;
}

bool is_absolute_ros_name(const std::string & name)
{
  static const std::regex pattern("^(?:/[A-Za-z0-9_]+)+$");
  return std::regex_match(name, pattern);
}

}  // namespace common
}  // namespace aws_iot_bridge
