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

#ifndef AWS_IOT_BRIDGE__COMMON__JSON_UTIL_HPP_
#define AWS_IOT_BRIDGE__COMMON__JSON_UTIL_HPP_

#include <json/json.h>

#include <initializer_list>
#include <string>

namespace aws_iot_bridge
{
namespace common
{

/// Generic JSON helpers (jsoncpp) shared by the bridges.

/// Parse a JSON string. Returns true on success and fills \p out; on failure
/// returns false and fills \p error with a human-readable message.
bool parse_json(const std::string & text, Json::Value & out, std::string & error);

/// Serialize a JSON value to a compact (no-whitespace) string.
std::string dump_json(const Json::Value & value);

/// The first member of the object \p entry whose name is not in \p expected, or
/// "" if there is none.
std::string unexpected_key(
  const Json::Value & entry, std::initializer_list<const char *> expected);

}  // namespace common
}  // namespace aws_iot_bridge

#endif  // AWS_IOT_BRIDGE__COMMON__JSON_UTIL_HPP_
