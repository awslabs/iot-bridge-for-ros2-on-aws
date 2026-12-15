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

#include "aws_iot_bridge/common/param_json.hpp"

#include <cstdint>
#include <string>
#include <vector>

#include "rcl_interfaces/msg/parameter_type.hpp"

namespace aws_iot_bridge
{
namespace common
{

namespace
{
using PT = rcl_interfaces::msg::ParameterType;
}  // namespace

Json::Value parameter_value_to_json(const rclcpp::ParameterValue & value)
{
  switch (value.get_type()) {
    case PT::PARAMETER_BOOL:
      return Json::Value(value.get<bool>());
    case PT::PARAMETER_INTEGER:
      return Json::Value(static_cast<Json::Int64>(value.get<int64_t>()));
    case PT::PARAMETER_DOUBLE:
      return Json::Value(value.get<double>());
    case PT::PARAMETER_STRING:
      return Json::Value(value.get<std::string>());
    case PT::PARAMETER_BOOL_ARRAY: {
        Json::Value a(Json::arrayValue);
        for (bool v : value.get<std::vector<bool>>()) {
          a.append(v);
        }
        return a;
      }
    case PT::PARAMETER_INTEGER_ARRAY: {
        Json::Value a(Json::arrayValue);
        for (int64_t v : value.get<std::vector<int64_t>>()) {
          a.append(static_cast<Json::Int64>(v));
        }
        return a;
      }
    case PT::PARAMETER_DOUBLE_ARRAY: {
        Json::Value a(Json::arrayValue);
        for (double v : value.get<std::vector<double>>()) {
          a.append(v);
        }
        return a;
      }
    case PT::PARAMETER_STRING_ARRAY: {
        Json::Value a(Json::arrayValue);
        for (const auto & v : value.get<std::vector<std::string>>()) {
          a.append(v);
        }
        return a;
      }
    case PT::PARAMETER_BYTE_ARRAY: {
        Json::Value a(Json::arrayValue);
        for (uint8_t v : value.get<std::vector<uint8_t>>()) {
          a.append(static_cast<Json::UInt>(v));
        }
        return a;
      }
    case PT::PARAMETER_NOT_SET:
    default:
      return Json::Value(Json::nullValue);
  }
}

namespace
{

// jsoncpp: isInt64() accepts 3.0, but not true or anything outside int64.
bool is_integer(const Json::Value & j) {return j.isInt64();}
bool is_byte(const Json::Value & j) {return j.isUInt() && j.asUInt() <= 255;}

// The array type whose element rule every element of \p j meets.
uint8_t infer_array_type(const Json::Value & j)
{
  auto all = [&j](bool (*fits)(const Json::Value &)) {
      for (const auto & e : j) {
        if (!fits(e)) {
          return false;
        }
      }
      return true;
    };
  if (j.empty()) {return PT::PARAMETER_STRING_ARRAY;}
  if (all([](const Json::Value & e) {return e.isBool();})) {return PT::PARAMETER_BOOL_ARRAY;}
  if (all(is_integer)) {return PT::PARAMETER_INTEGER_ARRAY;}
  if (all([](const Json::Value & e) {return e.isNumeric();})) {
    return PT::PARAMETER_DOUBLE_ARRAY;
  }
  if (all([](const Json::Value & e) {return e.isString();})) {
    return PT::PARAMETER_STRING_ARRAY;
  }
  return PT::PARAMETER_NOT_SET;
}

uint8_t infer_type(const Json::Value & j)
{
  if (j.isBool()) {return PT::PARAMETER_BOOL;}
  if (is_integer(j)) {return PT::PARAMETER_INTEGER;}
  if (j.isNumeric()) {return PT::PARAMETER_DOUBLE;}
  if (j.isString()) {return PT::PARAMETER_STRING;}
  if (j.isArray()) {return infer_array_type(j);}
  return PT::PARAMETER_NOT_SET;
}

// Elements of \p j converted with \p get, or false if one does not \p fit.
template<typename T, typename Fits, typename Get>
bool array_of(const Json::Value & j, Fits fits, Get get, std::vector<T> & out)
{
  if (!j.isArray()) {
    return false;
  }
  for (const auto & e : j) {
    if (!fits(e)) {
      return false;
    }
    out.push_back(get(e));
  }
  return true;
}

const char * type_name(uint8_t type)
{
  switch (type) {
    case PT::PARAMETER_BOOL: return "a bool";
    case PT::PARAMETER_INTEGER: return "an integer";
    case PT::PARAMETER_DOUBLE: return "a number";
    case PT::PARAMETER_STRING: return "a string";
    case PT::PARAMETER_BOOL_ARRAY: return "an array of bools";
    case PT::PARAMETER_INTEGER_ARRAY: return "an array of integers";
    case PT::PARAMETER_DOUBLE_ARRAY: return "an array of numbers";
    case PT::PARAMETER_STRING_ARRAY: return "an array of strings";
    case PT::PARAMETER_BYTE_ARRAY: return "an array of bytes (0-255)";
    default: return "a bool, number, string or array of one of those";
  }
}

}  // namespace

bool json_to_parameter_value(
  const Json::Value & json, uint8_t type,
  rclcpp::ParameterValue & out, std::string & error)
{
  if (type == PT::PARAMETER_NOT_SET) {
    type = infer_type(json);
  }
  bool ok = false;
  switch (type) {
    case PT::PARAMETER_BOOL:
      if ((ok = json.isBool())) {out = rclcpp::ParameterValue(json.asBool());}
      break;
    case PT::PARAMETER_INTEGER:
      if ((ok = is_integer(json))) {
        out = rclcpp::ParameterValue(static_cast<int64_t>(json.asInt64()));
      }
      break;
    case PT::PARAMETER_DOUBLE:
      if ((ok = json.isNumeric())) {out = rclcpp::ParameterValue(json.asDouble());}
      break;
    case PT::PARAMETER_STRING:
      if ((ok = json.isString())) {out = rclcpp::ParameterValue(json.asString());}
      break;
    case PT::PARAMETER_BOOL_ARRAY: {
        std::vector<bool> v;
        if ((ok = array_of(json, [](const Json::Value & e) {return e.isBool();},
          [](const Json::Value & e) {return e.asBool();}, v)))
        {
          out = rclcpp::ParameterValue(v);
        }
        break;
      }
    case PT::PARAMETER_INTEGER_ARRAY: {
        std::vector<int64_t> v;
        if ((ok = array_of(json, is_integer,
          [](const Json::Value & e) {return static_cast<int64_t>(e.asInt64());}, v)))
        {
          out = rclcpp::ParameterValue(v);
        }
        break;
      }
    case PT::PARAMETER_DOUBLE_ARRAY: {
        std::vector<double> v;
        if ((ok = array_of(json, [](const Json::Value & e) {return e.isNumeric();},
          [](const Json::Value & e) {return e.asDouble();}, v)))
        {
          out = rclcpp::ParameterValue(v);
        }
        break;
      }
    case PT::PARAMETER_STRING_ARRAY: {
        std::vector<std::string> v;
        if ((ok = array_of(json, [](const Json::Value & e) {return e.isString();},
          [](const Json::Value & e) {return e.asString();}, v)))
        {
          out = rclcpp::ParameterValue(v);
        }
        break;
      }
    case PT::PARAMETER_BYTE_ARRAY: {
        std::vector<uint8_t> v;
        if ((ok = array_of(json, is_byte,
          [](const Json::Value & e) {return static_cast<uint8_t>(e.asUInt());}, v)))
        {
          out = rclcpp::ParameterValue(v);
        }
        break;
      }
    default:
      break;
  }
  if (!ok) {
    Json::StreamWriterBuilder w;
    w["indentation"] = "";
    error = std::string("expected ") + type_name(type) + ", got " + Json::writeString(w, json);
  }
  return ok;
}

}  // namespace common
}  // namespace aws_iot_bridge
