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

#include "aws_iot_bridge/common/introspection_json.hpp"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>
#include <type_traits>

#include "aws_iot_bridge/common/json_util.hpp"
#include "rosidl_typesupport_introspection_cpp/field_types.hpp"
#include "rosidl_runtime_cpp/message_initialization.hpp"

namespace aws_iot_bridge
{
namespace common
{

namespace introspection = rosidl_typesupport_introspection_cpp;
using introspection::MessageMember;
using introspection::MessageMembers;

ScopedMessage::ScopedMessage(const MessageMembers * members)
: members_(members)
{
  buffer_ = new unsigned char[members_->size_of_];
  members_->init_function(buffer_, rosidl_runtime_cpp::MessageInitialization::ALL);
}

ScopedMessage::~ScopedMessage()
{
  if (buffer_) {
    members_->fini_function(buffer_);
    delete[] buffer_;
  }
}

const MessageMembers * as_members(const rosidl_message_type_support_t * introspection_handle)
{
  return static_cast<const MessageMembers *>(introspection_handle->data);
}

namespace
{

Json::Value scalar_to_json(const MessageMember & m, const void * field)
{
  switch (m.type_id_) {
    case introspection::ROS_TYPE_FLOAT:
      return Json::Value(static_cast<double>(*static_cast<const float *>(field)));
    case introspection::ROS_TYPE_DOUBLE:
      return Json::Value(*static_cast<const double *>(field));
    case introspection::ROS_TYPE_BOOLEAN:
      return Json::Value(*static_cast<const bool *>(field));
    case introspection::ROS_TYPE_OCTET:
    case introspection::ROS_TYPE_UINT8:
      return Json::Value(static_cast<Json::UInt>(*static_cast<const uint8_t *>(field)));
    case introspection::ROS_TYPE_CHAR:
    case introspection::ROS_TYPE_INT8:
      return Json::Value(static_cast<Json::Int>(*static_cast<const int8_t *>(field)));
    case introspection::ROS_TYPE_UINT16:
      return Json::Value(static_cast<Json::UInt>(*static_cast<const uint16_t *>(field)));
    case introspection::ROS_TYPE_INT16:
      return Json::Value(static_cast<Json::Int>(*static_cast<const int16_t *>(field)));
    case introspection::ROS_TYPE_UINT32:
      return Json::Value(static_cast<Json::UInt>(*static_cast<const uint32_t *>(field)));
    case introspection::ROS_TYPE_INT32:
      return Json::Value(static_cast<Json::Int>(*static_cast<const int32_t *>(field)));
    case introspection::ROS_TYPE_UINT64:
      return Json::Value(static_cast<Json::UInt64>(*static_cast<const uint64_t *>(field)));
    case introspection::ROS_TYPE_INT64:
      return Json::Value(static_cast<Json::Int64>(*static_cast<const int64_t *>(field)));
    case introspection::ROS_TYPE_STRING:
      return Json::Value(*static_cast<const std::string *>(field));
    default:
      throw std::runtime_error(
              "introspection json: unsupported scalar type_id " + std::to_string(m.type_id_));
  }
}

// ---- JSON -> message: nothing is rounded, truncated or guessed ----
// A value that does not fit its field, an array of the wrong size, and a key
// that is not a field all fail the conversion, with the path of the offender.

[[noreturn]] void fail(const std::string & path, const std::string & problem)
{
  throw std::runtime_error(path.empty() ? problem : path + ": " + problem);
}

std::string child_path(const std::string & path, const char * name)
{
  return path.empty() ? name : path + "." + name;
}

// rosidl gives a message with no fields (std_msgs/Empty, an empty service
// response) one placeholder field, which is not part of the message's
// definition: it is neither written to JSON nor accepted from it.
constexpr char kEmptyPlaceholder[] = "structure_needs_at_least_one_member";

bool is_placeholder(const MessageMembers * members, const MessageMember & m)
{
  return members->member_count_ == 1 && std::strcmp(m.name_, kEmptyPlaceholder) == 0;
}

template<typename T>
void set_integer(const Json::Value & v, void * field, const std::string & path)
{
  using Limits = std::numeric_limits<T>;
  bool fits = false;
  if constexpr (std::is_signed<T>::value) {
    fits = v.isInt64() && v.asInt64() >= Limits::min() && v.asInt64() <= Limits::max();
    if (fits) {
      *static_cast<T *>(field) = static_cast<T>(v.asInt64());
    }
  } else {
    fits = v.isUInt64() && v.asUInt64() <= Limits::max();
    if (fits) {
      *static_cast<T *>(field) = static_cast<T>(v.asUInt64());
    }
  }
  if (!fits) {
    fail(
      path, "expected an integer from " + std::to_string(Limits::min()) + " to " +
      std::to_string(Limits::max()) + ", got " + dump_json(v));
  }
}

void json_to_scalar(
  const MessageMember & m, const Json::Value & v, void * field, const std::string & path)
{
  switch (m.type_id_) {
    case introspection::ROS_TYPE_FLOAT:
    case introspection::ROS_TYPE_DOUBLE:
      if (!v.isNumeric()) {
        fail(path, "expected a number, got " + dump_json(v));
      }
      if (m.type_id_ == introspection::ROS_TYPE_DOUBLE) {
        *static_cast<double *>(field) = v.asDouble();
      } else {
        if (std::fabs(v.asDouble()) > std::numeric_limits<float>::max()) {
          fail(path, "out of range for a float32: " + dump_json(v));
        }
        *static_cast<float *>(field) = static_cast<float>(v.asDouble());
      }
      break;
    case introspection::ROS_TYPE_BOOLEAN:
      if (!v.isBool()) {
        fail(path, "expected a boolean, got " + dump_json(v));
      }
      *static_cast<bool *>(field) = v.asBool();
      break;
    case introspection::ROS_TYPE_OCTET:
    case introspection::ROS_TYPE_UINT8:
      set_integer<uint8_t>(v, field, path);
      break;
    case introspection::ROS_TYPE_CHAR:
    case introspection::ROS_TYPE_INT8:
      set_integer<int8_t>(v, field, path);
      break;
    case introspection::ROS_TYPE_UINT16:
      set_integer<uint16_t>(v, field, path);
      break;
    case introspection::ROS_TYPE_INT16:
      set_integer<int16_t>(v, field, path);
      break;
    case introspection::ROS_TYPE_UINT32:
      set_integer<uint32_t>(v, field, path);
      break;
    case introspection::ROS_TYPE_INT32:
      set_integer<int32_t>(v, field, path);
      break;
    case introspection::ROS_TYPE_UINT64:
      set_integer<uint64_t>(v, field, path);
      break;
    case introspection::ROS_TYPE_INT64:
      set_integer<int64_t>(v, field, path);
      break;
    case introspection::ROS_TYPE_STRING:
      if (!v.isString()) {
        fail(path, "expected a string, got " + dump_json(v));
      }
      *static_cast<std::string *>(field) = v.asString();
      break;
    default:
      fail(path, "unsupported scalar type_id " + std::to_string(m.type_id_));
  }
}

Json::Value nested_to_json(const MessageMember & m, const void * field)
{
  const auto * sub = static_cast<const MessageMembers *>(m.members_->data);
  return message_to_json(sub, field);
}

void json_to_message_at(
  const MessageMembers * members, const Json::Value & json, void * ros_message,
  const std::string & path);

void json_to_nested(
  const MessageMember & m, const Json::Value & v, void * field, const std::string & path)
{
  const auto * sub = static_cast<const MessageMembers *>(m.members_->data);
  json_to_message_at(sub, v, field, path);
}

Json::Value member_to_json(const MessageMember & m, const void * msg)
{
  const void * field = static_cast<const uint8_t *>(msg) + m.offset_;

  auto one = [&](const void * elem) -> Json::Value {
      if (m.type_id_ == introspection::ROS_TYPE_MESSAGE) {
        return nested_to_json(m, elem);
      }
      return scalar_to_json(m, elem);
    };

  if (!m.is_array_) {
    return one(field);
  }
  Json::Value arr(Json::arrayValue);
  const size_t count = m.size_function ? m.size_function(field) : m.array_size_;
  for (size_t i = 0; i < count; ++i) {
    if (m.get_const_function) {
      arr.append(one(m.get_const_function(field, i)));
    } else {
      // std::vector<bool> has no addressable elements: copy each one out.
      bool element = false;
      m.fetch_function(field, i, &element);
      arr.append(one(&element));
    }
  }
  return arr;
}

void json_to_member(
  const MessageMember & m, const Json::Value & v, void * msg, const std::string & path)
{
  void * field = static_cast<uint8_t *>(msg) + m.offset_;

  auto set_one = [&](const Json::Value & jv, void * elem, const std::string & elem_path) {
      if (m.type_id_ == introspection::ROS_TYPE_MESSAGE) {
        json_to_nested(m, jv, elem, elem_path);
      } else {
        json_to_scalar(m, jv, elem, elem_path);
      }
    };

  if (!m.is_array_) {
    set_one(v, field, path);
    return;
  }
  if (!v.isArray()) {
    fail(path, "expected an array, got " + dump_json(v));
  }
  const size_t count = v.size();
  if (m.array_size_ > 0 && !m.is_upper_bound_ && count != m.array_size_) {
    fail(
      path, "expected exactly " + std::to_string(m.array_size_) + " elements, got " +
      std::to_string(count));
  }
  if (m.is_upper_bound_ && count > m.array_size_) {
    fail(
      path, "expected at most " + std::to_string(m.array_size_) + " elements, got " +
      std::to_string(count));
  }
  if (m.resize_function) {
    m.resize_function(field, count);
  }
  for (size_t i = 0; i < count; ++i) {
    const Json::Value & element_json = v[static_cast<Json::ArrayIndex>(i)];
    const std::string element_path = path + "[" + std::to_string(i) + "]";
    if (m.get_function) {
      set_one(element_json, m.get_function(field, i), element_path);
    } else {
      // std::vector<bool> has no addressable elements: copy each one in.
      bool element = false;
      set_one(element_json, &element, element_path);
      m.assign_function(field, i, &element);
    }
  }
}

void json_to_message_at(
  const MessageMembers * members, const Json::Value & json, void * ros_message,
  const std::string & path)
{
  if (!json.isObject()) {
    fail(path, "expected an object, got " + dump_json(json));
  }
  for (uint32_t i = 0; i < members->member_count_; ++i) {
    const MessageMember & m = members->members_[i];
    if (json.isMember(m.name_) && !is_placeholder(members, m)) {
      json_to_member(m, json[m.name_], ros_message, child_path(path, m.name_));
    }
  }
  for (const auto & key : json.getMemberNames()) {
    bool known = false;
    for (uint32_t i = 0; i < members->member_count_; ++i) {
      const MessageMember & m = members->members_[i];
      known = known || (key == m.name_ && !is_placeholder(members, m));
    }
    if (!known) {
      fail(child_path(path, key.c_str()), "unknown field");
    }
  }
}

}  // namespace

Json::Value message_to_json(const MessageMembers * members, const void * ros_message)
{
  Json::Value obj(Json::objectValue);
  for (uint32_t i = 0; i < members->member_count_; ++i) {
    const MessageMember & m = members->members_[i];
    if (!is_placeholder(members, m)) {
      obj[m.name_] = member_to_json(m, ros_message);
    }
  }
  return obj;
}

void json_to_message(const MessageMembers * members, const Json::Value & json, void * ros_message)
{
  json_to_message_at(members, json, ros_message, "");
}

}  // namespace common
}  // namespace aws_iot_bridge
