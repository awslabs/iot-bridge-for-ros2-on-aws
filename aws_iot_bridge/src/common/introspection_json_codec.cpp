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

#include "aws_iot_bridge/common/introspection_json_codec.hpp"

#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

#include "aws_iot_bridge/common/introspection_json.hpp"
#include "json/json.h"
#include "rcl/types.h"
#include "rclcpp/typesupport_helpers.hpp"
#include "rcutils/allocator.h"
#include "rmw/rmw.h"
#include "rmw/serialized_message.h"
#include "rosidl_typesupport_introspection_cpp/identifier.hpp"
#include "rosidl_typesupport_introspection_cpp/message_introspection.hpp"

namespace aws_iot_bridge
{
namespace common
{

using rosidl_typesupport_introspection_cpp::MessageMembers;

const IntrospectionJsonCodec::TypeSupport &
IntrospectionJsonCodec::get_type_support(const std::string & type_name)
{
  std::lock_guard<std::mutex> lock(cache_mutex_);
  auto it = cache_.find(type_name);
  if (it != cache_.end()) {
    return it->second;
  }

  TypeSupport ts;

  ts.rmw_library = rclcpp::get_typesupport_library(type_name, "rosidl_typesupport_cpp");
  ts.rmw_handle = rclcpp::get_message_typesupport_handle(
    type_name, "rosidl_typesupport_cpp", *ts.rmw_library);

  ts.introspection_library = rclcpp::get_typesupport_library(
    type_name, "rosidl_typesupport_introspection_cpp");
  ts.introspection_handle = rclcpp::get_message_typesupport_handle(
    type_name, "rosidl_typesupport_introspection_cpp", *ts.introspection_library);

  auto result = cache_.emplace(type_name, std::move(ts));
  return result.first->second;
}

std::string IntrospectionJsonCodec::encode(
  const std::string & type_name, const rclcpp::SerializedMessage & msg)
{
  const TypeSupport & ts = get_type_support(type_name);
  const MessageMembers * members = as_members(ts.introspection_handle);

  ScopedMessage instance(members);

  const rmw_ret_t ret = rmw_deserialize(
    &msg.get_rcl_serialized_message(), ts.rmw_handle, instance.get());
  if (ret != RMW_RET_OK) {
    throw std::runtime_error("introspection codec: rmw_deserialize failed for " + type_name);
  }

  const Json::Value json = message_to_json(members, instance.get());

  Json::StreamWriterBuilder builder;
  builder["indentation"] = "";  // compact
  return Json::writeString(builder, json);
}

rclcpp::SerializedMessage IntrospectionJsonCodec::decode(
  const std::string & type_name, const std::string & payload)
{
  const TypeSupport & ts = get_type_support(type_name);
  const MessageMembers * members = as_members(ts.introspection_handle);

  Json::Value json;
  Json::CharReaderBuilder reader;
  std::string errs;
  const std::unique_ptr<Json::CharReader> r(reader.newCharReader());
  if (!r->parse(payload.data(), payload.data() + payload.size(), &json, &errs)) {
    throw std::runtime_error("introspection codec: JSON parse failed: " + errs);
  }

  ScopedMessage instance(members);
  json_to_message(members, json, instance.get());

  rclcpp::SerializedMessage serialized;
  const rmw_ret_t ret = rmw_serialize(
    instance.get(), ts.rmw_handle, &serialized.get_rcl_serialized_message());
  if (ret != RMW_RET_OK) {
    throw std::runtime_error("introspection codec: rmw_serialize failed for " + type_name);
  }
  return serialized;
}

}  // namespace common
}  // namespace aws_iot_bridge
