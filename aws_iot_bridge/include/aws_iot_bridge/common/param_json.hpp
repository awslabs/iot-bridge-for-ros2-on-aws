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

#ifndef AWS_IOT_BRIDGE__COMMON__PARAM_JSON_HPP_
#define AWS_IOT_BRIDGE__COMMON__PARAM_JSON_HPP_

#include <string>

#include "json/json.h"
#include "rclcpp/parameter_value.hpp"

namespace aws_iot_bridge
{
namespace common
{

/// Convert a ROS ParameterValue to a JSON value for a shadow document.
///
/// Mapping (ROS type -> JSON):
///   BOOL          -> bool
///   INTEGER       -> int64
///   DOUBLE        -> double
///   STRING        -> string
///   BOOL_ARRAY    -> array[bool]
///   INTEGER_ARRAY -> array[int64]
///   DOUBLE_ARRAY  -> array[double]
///   STRING_ARRAY  -> array[string]
///   BYTE_ARRAY    -> array[uint] (0-255)
///   NOT_SET       -> null
Json::Value parameter_value_to_json(const rclcpp::ParameterValue & value);

/// Convert a JSON value to a ROS ParameterValue of type \p type, the
/// parameter's declared type on the node.
///
/// The value must fit the type: BOOL takes a bool; INTEGER an integral number
/// within int64 (`3` or `3.0`); DOUBLE any number; STRING a string; BYTE_ARRAY
/// integers 0-255; the other arrays an array whose every element fits the
/// element type. Nothing is rounded or truncated.
///
/// PARAMETER_NOT_SET (a parameter the node has not declared) infers the type
/// from the JSON: bool -> BOOL, integral number -> INTEGER, other number ->
/// DOUBLE, string -> STRING; an array of bools, integers, numbers (integers and
/// reals mixed) or strings -> that array type; an empty array -> STRING_ARRAY.
///
/// \returns false, with a human-readable \p error, if the value does not fit.
bool json_to_parameter_value(
  const Json::Value & json, uint8_t type,
  rclcpp::ParameterValue & out, std::string & error);

}  // namespace common
}  // namespace aws_iot_bridge

#endif  // AWS_IOT_BRIDGE__COMMON__PARAM_JSON_HPP_
