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

#ifndef AWS_IOT_BRIDGE__COMMON__INTROSPECTION_JSON_HPP_
#define AWS_IOT_BRIDGE__COMMON__INTROSPECTION_JSON_HPP_

#include "json/json.h"
#include "rosidl_typesupport_introspection_cpp/message_introspection.hpp"

namespace aws_iot_bridge
{
namespace common
{

/// RAII owner of a ROS message instance allocated from its introspection
/// MessageMembers: owns the raw buffer and runs the type's init/fini.
class ScopedMessage
{
public:
  explicit ScopedMessage(
    const rosidl_typesupport_introspection_cpp::MessageMembers * members);
  ~ScopedMessage();

  ScopedMessage(const ScopedMessage &) = delete;
  ScopedMessage & operator=(const ScopedMessage &) = delete;

  void * get() {return buffer_;}

private:
  const rosidl_typesupport_introspection_cpp::MessageMembers * members_;
  unsigned char * buffer_ = nullptr;
};

/// Extract the introspection MessageMembers from an introspection typesupport
/// handle.
const rosidl_typesupport_introspection_cpp::MessageMembers * as_members(
  const rosidl_message_type_support_t * introspection_handle);

/// Walk a typed message instance -> JSON object (keys = field names).
Json::Value message_to_json(
  const rosidl_typesupport_introspection_cpp::MessageMembers * members,
  const void * ros_message);

/// Populate a typed message instance from a JSON object. Absent fields keep
/// their init_function defaults. Nothing is rounded, truncated or guessed: a
/// value that does not fit its field (an integer must be integral and within
/// the field's range; a bool takes only a bool, a string only a string, a
/// float any number in range), an array of the wrong size (exactly N for a
/// fixed-size array, at most N for a bounded one), a value of the wrong kind
/// (an object, an array) and a key that is not a field of the message all throw
/// std::runtime_error naming the offender, e.g. `linear.x: expected a number,
/// got "fast"`. The message may be half filled when it throws.
void json_to_message(
  const rosidl_typesupport_introspection_cpp::MessageMembers * members,
  const Json::Value & json,
  void * ros_message);

}  // namespace common
}  // namespace aws_iot_bridge

#endif  // AWS_IOT_BRIDGE__COMMON__INTROSPECTION_JSON_HPP_
