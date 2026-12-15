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

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

#include "aws_iot_bridge/common/json_util.hpp"
#include "aws_iot_bridge/common/param_json.hpp"
#include "rcl_interfaces/msg/parameter_type.hpp"

using aws_iot_bridge::common::json_to_parameter_value;
using aws_iot_bridge::common::parameter_value_to_json;
using PT = rcl_interfaces::msg::ParameterType;

namespace
{
Json::Value json(const std::string & text)
{
  Json::Value v;
  std::string err;
  EXPECT_TRUE(aws_iot_bridge::common::parse_json(text, v, err)) << err;
  return v;
}

// The value \p text converts to as \p type; fails the test if it does not fit.
rclcpp::ParameterValue to_param(const std::string & text, uint8_t type)
{
  rclcpp::ParameterValue out;
  std::string error;
  EXPECT_TRUE(json_to_parameter_value(json(text), type, out, error)) << text << ": " << error;
  return out;
}

// The error for \p text as \p type; fails the test if it fits.
std::string rejection(const std::string & text, uint8_t type)
{
  rclcpp::ParameterValue out;
  std::string error;
  EXPECT_FALSE(json_to_parameter_value(json(text), type, out, error)) << text << " was accepted";
  return error;
}
}  // namespace

// ---- ROS -> JSON ----
TEST(ParamJsonTest, ScalarsToJson)
{
  EXPECT_EQ(parameter_value_to_json(rclcpp::ParameterValue(true)), json("true"));
  EXPECT_EQ(parameter_value_to_json(rclcpp::ParameterValue(int64_t{42})), json("42"));
  EXPECT_EQ(parameter_value_to_json(rclcpp::ParameterValue(3.5)), json("3.5"));
  EXPECT_EQ(parameter_value_to_json(rclcpp::ParameterValue(std::string("hi"))), json("\"hi\""));
  EXPECT_TRUE(parameter_value_to_json(rclcpp::ParameterValue()).isNull());
}

TEST(ParamJsonTest, ArraysToJson)
{
  EXPECT_EQ(
    parameter_value_to_json(rclcpp::ParameterValue(std::vector<bool>{true, false})),
    json("[true,false]"));
  EXPECT_EQ(
    parameter_value_to_json(rclcpp::ParameterValue(std::vector<int64_t>{1, -2})),
    json("[1,-2]"));
  EXPECT_EQ(
    parameter_value_to_json(rclcpp::ParameterValue(std::vector<double>{0.5, 2.0})),
    json("[0.5,2.0]"));
  EXPECT_EQ(
    parameter_value_to_json(rclcpp::ParameterValue(std::vector<std::string>{"a", "b"})),
    json("[\"a\",\"b\"]"));
  // Bytes are unsigned JSON integers, which jsoncpp's == tells from signed ones.
  EXPECT_EQ(
    aws_iot_bridge::common::dump_json(
      parameter_value_to_json(rclcpp::ParameterValue(std::vector<uint8_t>{0, 255}))),
    "[0,255]");
}

// ---- JSON -> ROS, to the declared type ----
TEST(ParamJsonTest, ScalarsToTheirDeclaredType)
{
  EXPECT_EQ(to_param("true", PT::PARAMETER_BOOL), rclcpp::ParameterValue(true));
  EXPECT_EQ(to_param("-7", PT::PARAMETER_INTEGER), rclcpp::ParameterValue(int64_t{-7}));
  EXPECT_EQ(to_param("2.5", PT::PARAMETER_DOUBLE), rclcpp::ParameterValue(2.5));
  EXPECT_EQ(
    to_param("\"x\"", PT::PARAMETER_STRING), rclcpp::ParameterValue(std::string("x")));
}

// A whole number is a valid value for a double parameter, and a real with no
// fraction for an integer one.
TEST(ParamJsonTest, WholeNumbersFitDoubleAndIntegerParameters)
{
  const auto as_double = to_param("1", PT::PARAMETER_DOUBLE);
  EXPECT_EQ(as_double.get_type(), PT::PARAMETER_DOUBLE);
  EXPECT_DOUBLE_EQ(as_double.get<double>(), 1.0);
  EXPECT_EQ(to_param("3.0", PT::PARAMETER_INTEGER), rclcpp::ParameterValue(int64_t{3}));
  EXPECT_EQ(
    to_param("[1, 2.5]", PT::PARAMETER_DOUBLE_ARRAY),
    rclcpp::ParameterValue(std::vector<double>{1.0, 2.5}));
}

TEST(ParamJsonTest, ArraysToTheirDeclaredType)
{
  EXPECT_EQ(
    to_param("[true, false]", PT::PARAMETER_BOOL_ARRAY),
    rclcpp::ParameterValue(std::vector<bool>{true, false}));
  EXPECT_EQ(
    to_param("[1, 2, 3]", PT::PARAMETER_INTEGER_ARRAY),
    rclcpp::ParameterValue(std::vector<int64_t>{1, 2, 3}));
  EXPECT_EQ(
    to_param("[\"a\", \"b\"]", PT::PARAMETER_STRING_ARRAY),
    rclcpp::ParameterValue(std::vector<std::string>{"a", "b"}));
  EXPECT_EQ(
    to_param("[0, 255]", PT::PARAMETER_BYTE_ARRAY),
    rclcpp::ParameterValue(std::vector<uint8_t>{0, 255}));
  EXPECT_EQ(
    to_param("[]", PT::PARAMETER_DOUBLE_ARRAY),
    rclcpp::ParameterValue(std::vector<double>{}));
}

// Nothing is rounded, truncated or reinterpreted: a value that does not fit
// is refused, and the error names the type expected and the value given.
TEST(ParamJsonTest, ValuesThatDoNotFitAreRefused)
{
  EXPECT_EQ(rejection("1.5", PT::PARAMETER_INTEGER), "expected an integer, got 1.5");
  EXPECT_EQ(rejection("\"fast\"", PT::PARAMETER_DOUBLE), "expected a number, got \"fast\"");
  EXPECT_EQ(rejection("1", PT::PARAMETER_BOOL), "expected a bool, got 1");
  EXPECT_EQ(rejection("true", PT::PARAMETER_INTEGER), "expected an integer, got true");
  EXPECT_EQ(rejection("5", PT::PARAMETER_STRING), "expected a string, got 5");
  EXPECT_EQ(
    rejection("9223372036854775808", PT::PARAMETER_INTEGER),
    "expected an integer, got 9223372036854775808");
  EXPECT_EQ(
    rejection("[1, 2.5]", PT::PARAMETER_INTEGER_ARRAY),
    "expected an array of integers, got [1,2.5]");
  EXPECT_EQ(
    rejection("[0, 256]", PT::PARAMETER_BYTE_ARRAY),
    "expected an array of bytes (0-255), got [0,256]");
  EXPECT_EQ(
    rejection("[-1]", PT::PARAMETER_BYTE_ARRAY),
    "expected an array of bytes (0-255), got [-1]");
  EXPECT_EQ(
    rejection("[true, 1]", PT::PARAMETER_BOOL_ARRAY),
    "expected an array of bools, got [true,1]");
  EXPECT_EQ(
    rejection("[\"a\", 1]", PT::PARAMETER_STRING_ARRAY),
    "expected an array of strings, got [\"a\",1]");
  EXPECT_EQ(
    rejection("[1, \"a\"]", PT::PARAMETER_DOUBLE_ARRAY),
    "expected an array of numbers, got [1,\"a\"]");
  // A scalar for an array parameter.
  EXPECT_EQ(rejection("true", PT::PARAMETER_BOOL_ARRAY), "expected an array of bools, got true");
  EXPECT_EQ(rejection("1", PT::PARAMETER_INTEGER_ARRAY), "expected an array of integers, got 1");
  EXPECT_EQ(rejection("1", PT::PARAMETER_DOUBLE_ARRAY), "expected an array of numbers, got 1");
  EXPECT_EQ(
    rejection("\"a\"", PT::PARAMETER_STRING_ARRAY), "expected an array of strings, got \"a\"");
  EXPECT_EQ(
    rejection("7", PT::PARAMETER_BYTE_ARRAY), "expected an array of bytes (0-255), got 7");
}

// ---- JSON -> ROS, type inferred (parameter not declared) ----
TEST(ParamJsonTest, UndeclaredScalarTypeIsInferred)
{
  EXPECT_EQ(to_param("true", PT::PARAMETER_NOT_SET), rclcpp::ParameterValue(true));
  EXPECT_EQ(to_param("5", PT::PARAMETER_NOT_SET), rclcpp::ParameterValue(int64_t{5}));
  EXPECT_EQ(to_param("0.25", PT::PARAMETER_NOT_SET), rclcpp::ParameterValue(0.25));
  EXPECT_EQ(
    to_param("\"s\"", PT::PARAMETER_NOT_SET), rclcpp::ParameterValue(std::string("s")));
}

// An array's type comes from all of its elements, so an integer first element
// does not turn the reals after it into integers.
TEST(ParamJsonTest, UndeclaredArrayTypeComesFromAllElements)
{
  EXPECT_EQ(
    to_param("[true]", PT::PARAMETER_NOT_SET), rclcpp::ParameterValue(std::vector<bool>{true}));
  EXPECT_EQ(
    to_param("[1, 2]", PT::PARAMETER_NOT_SET),
    rclcpp::ParameterValue(std::vector<int64_t>{1, 2}));
  EXPECT_EQ(
    to_param("[1, 2.5]", PT::PARAMETER_NOT_SET),
    rclcpp::ParameterValue(std::vector<double>{1.0, 2.5}));
  EXPECT_EQ(
    to_param("[\"a\"]", PT::PARAMETER_NOT_SET),
    rclcpp::ParameterValue(std::vector<std::string>{"a"}));
  EXPECT_EQ(
    to_param("[]", PT::PARAMETER_NOT_SET), rclcpp::ParameterValue(std::vector<std::string>{}));
}

TEST(ParamJsonTest, UndeclaredValueWithNoParameterTypeIsRefused)
{
  const std::string expected = "expected a bool, number, string or array of one of those, got ";
  EXPECT_EQ(rejection("null", PT::PARAMETER_NOT_SET), expected + "null");
  EXPECT_EQ(rejection("{\"a\":1}", PT::PARAMETER_NOT_SET), expected + "{\"a\":1}");
  EXPECT_EQ(rejection("[1, \"a\"]", PT::PARAMETER_NOT_SET), expected + "[1,\"a\"]");
}

// What the bridge reports is what it accepts back.
TEST(ParamJsonTest, ReportedValuesConvertBackUnchanged)
{
  const std::vector<rclcpp::ParameterValue> values{
    rclcpp::ParameterValue(false),
    rclcpp::ParameterValue(int64_t{-3}),
    rclcpp::ParameterValue(0.125),
    rclcpp::ParameterValue(std::string("v")),
    rclcpp::ParameterValue(std::vector<bool>{false}),
    rclcpp::ParameterValue(std::vector<int64_t>{4, 5}),
    rclcpp::ParameterValue(std::vector<double>{1.0, 1.5}),
    rclcpp::ParameterValue(std::vector<std::string>{"x"}),
    rclcpp::ParameterValue(std::vector<uint8_t>{7}),
  };
  for (const auto & value : values) {
    rclcpp::ParameterValue back;
    std::string error;
    ASSERT_TRUE(
      json_to_parameter_value(parameter_value_to_json(value), value.get_type(), back, error))
      << error;
    EXPECT_EQ(back, value) << rclcpp::to_string(value);
  }
}
