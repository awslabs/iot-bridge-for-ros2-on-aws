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
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "aws_iot_bridge/common/introspection_json.hpp"
#include "aws_iot_bridge/common/json_util.hpp"
#include "example_interfaces/msg/w_string.hpp"
#include "geometry_msgs/msg/pose_array.hpp"
#include "geometry_msgs/msg/pose_with_covariance.hpp"
#include "geometry_msgs/msg/twist.hpp"
#include "json/json.h"
#include "rcl_interfaces/msg/parameter_descriptor.hpp"
#include "rcl_interfaces/msg/parameter_value.hpp"
#include "rclcpp/typesupport_helpers.hpp"
#include "rcpputils/shared_library.hpp"
#include "rosidl_typesupport_introspection_cpp/field_types.hpp"
#include "sensor_msgs/msg/joint_state.hpp"
#include "std_msgs/msg/bool.hpp"
#include "std_msgs/msg/byte.hpp"
#include "std_msgs/msg/char.hpp"
#include "std_msgs/msg/empty.hpp"
#include "std_msgs/msg/float32.hpp"
#include "std_msgs/msg/float64.hpp"
#include "std_msgs/msg/int16.hpp"
#include "std_msgs/msg/int32.hpp"
#include "std_msgs/msg/int64.hpp"
#include "std_msgs/msg/int8.hpp"
#include "std_msgs/msg/string.hpp"
#include "std_msgs/msg/u_int16.hpp"
#include "std_msgs/msg/u_int32.hpp"
#include "std_msgs/msg/u_int64.hpp"
#include "std_msgs/msg/u_int8.hpp"

using aws_iot_bridge::common::as_members;
using aws_iot_bridge::common::dump_json;
using aws_iot_bridge::common::json_to_message;
using aws_iot_bridge::common::message_to_json;

namespace
{
// A ROS message type's introspection members, kept loaded.
struct Introspection
{
  explicit Introspection(const std::string & type)
  : library(rclcpp::get_typesupport_library(type, "rosidl_typesupport_introspection_cpp")),
    members(
      as_members(
        rclcpp::get_message_typesupport_handle(
          type, "rosidl_typesupport_introspection_cpp", *library)))
  {
  }
  std::shared_ptr<rcpputils::SharedLibrary> library;
  const rosidl_typesupport_introspection_cpp::MessageMembers * members;
};

Json::Value parse(const std::string & text)
{
  Json::Value doc;
  std::string error;
  EXPECT_TRUE(aws_iot_bridge::common::parse_json(text, doc, error)) << error << ": " << text;
  return doc;
}

template<typename Msg>
Json::Value to_json(const std::string & type, const Msg & msg)
{
  return message_to_json(Introspection(type).members, &msg);
}

template<typename Msg>
Msg from_json(const std::string & type, const std::string & json)
{
  Msg msg;
  json_to_message(Introspection(type).members, parse(json), &msg);
  return msg;
}

// The error json_to_message throws for \p json, or "" if it does not.
std::string error_of(const std::string & type, const std::string & json)
{
  const Introspection introspection(type);
  aws_iot_bridge::common::ScopedMessage msg(introspection.members);
  try {
    json_to_message(introspection.members, parse(json), msg.get());
  } catch (const std::runtime_error & e) {
    return e.what();
  }
  return "";
}
}  // namespace

// ---- Every scalar type, both ways, at its limits ----
TEST(IntrospectionJsonTest, IntegersOfEverySizeRoundTripAtTheirLimits)
{
  EXPECT_EQ(from_json<std_msgs::msg::Int8>("std_msgs/msg/Int8", R"({"data":-128})").data, -128);
  EXPECT_EQ(from_json<std_msgs::msg::Int8>("std_msgs/msg/Int8", R"({"data":127})").data, 127);
  EXPECT_EQ(from_json<std_msgs::msg::UInt8>("std_msgs/msg/UInt8", R"({"data":255})").data, 255);
  EXPECT_EQ(
    from_json<std_msgs::msg::Int16>("std_msgs/msg/Int16", R"({"data":-32768})").data, -32768);
  EXPECT_EQ(
    from_json<std_msgs::msg::UInt16>("std_msgs/msg/UInt16", R"({"data":65535})").data, 65535);
  EXPECT_EQ(
    from_json<std_msgs::msg::Int32>("std_msgs/msg/Int32", R"({"data":-2147483648})").data,
    INT32_MIN);
  EXPECT_EQ(
    from_json<std_msgs::msg::UInt32>("std_msgs/msg/UInt32", R"({"data":4294967295})").data,
    UINT32_MAX);
  EXPECT_EQ(
    from_json<std_msgs::msg::Int64>("std_msgs/msg/Int64", R"({"data":-9223372036854775808})").data,
    INT64_MIN);
  EXPECT_EQ(
    from_json<std_msgs::msg::UInt64>("std_msgs/msg/UInt64", R"({"data":18446744073709551615})")
    .data,
    UINT64_MAX);
  EXPECT_EQ(from_json<std_msgs::msg::Byte>("std_msgs/msg/Byte", R"({"data":200})").data, 200);
  EXPECT_EQ(from_json<std_msgs::msg::Char>("std_msgs/msg/Char", R"({"data":65})").data, 65);

  std_msgs::msg::Int8 i8;
  i8.data = -128;
  EXPECT_EQ(to_json("std_msgs/msg/Int8", i8)["data"].asInt(), -128);
  std_msgs::msg::UInt8 u8;
  u8.data = 255;
  EXPECT_EQ(to_json("std_msgs/msg/UInt8", u8)["data"].asUInt(), 255u);
  std_msgs::msg::Int16 i16;
  i16.data = -32768;
  EXPECT_EQ(to_json("std_msgs/msg/Int16", i16)["data"].asInt(), -32768);
  std_msgs::msg::UInt16 u16;
  u16.data = 65535;
  EXPECT_EQ(to_json("std_msgs/msg/UInt16", u16)["data"].asUInt(), 65535u);
  std_msgs::msg::Int32 i32;
  i32.data = INT32_MIN;
  EXPECT_EQ(to_json("std_msgs/msg/Int32", i32)["data"].asInt(), INT32_MIN);
  std_msgs::msg::UInt32 u32;
  u32.data = UINT32_MAX;
  EXPECT_EQ(to_json("std_msgs/msg/UInt32", u32)["data"].asUInt(), UINT32_MAX);
  std_msgs::msg::Int64 i64;
  i64.data = INT64_MIN;
  EXPECT_EQ(to_json("std_msgs/msg/Int64", i64)["data"].asInt64(), INT64_MIN);
  std_msgs::msg::UInt64 u64;
  u64.data = UINT64_MAX;
  EXPECT_EQ(to_json("std_msgs/msg/UInt64", u64)["data"].asUInt64(), UINT64_MAX);
  std_msgs::msg::Byte byte;
  byte.data = 200;
  EXPECT_EQ(to_json("std_msgs/msg/Byte", byte)["data"].asUInt(), 200u);
  std_msgs::msg::Char ch;
  ch.data = 65;
  EXPECT_EQ(to_json("std_msgs/msg/Char", ch)["data"].asUInt(), 65u);
}

TEST(IntrospectionJsonTest, FloatsBoolsAndStringsRoundTrip)
{
  EXPECT_FLOAT_EQ(
    from_json<std_msgs::msg::Float32>("std_msgs/msg/Float32", R"({"data":1.5})").data, 1.5f);
  EXPECT_FLOAT_EQ(
    from_json<std_msgs::msg::Float32>("std_msgs/msg/Float32", R"({"data":3})").data, 3.0f);
  EXPECT_DOUBLE_EQ(
    from_json<std_msgs::msg::Float64>("std_msgs/msg/Float64", R"({"data":-2.25})").data, -2.25);
  EXPECT_TRUE(from_json<std_msgs::msg::Bool>("std_msgs/msg/Bool", R"({"data":true})").data);
  EXPECT_EQ(
    from_json<std_msgs::msg::String>("std_msgs/msg/String", R"({"data":"hi"})").data, "hi");

  std_msgs::msg::Float32 f;
  f.data = 0.5f;
  EXPECT_DOUBLE_EQ(to_json("std_msgs/msg/Float32", f)["data"].asDouble(), 0.5);
  std_msgs::msg::Float64 d;
  d.data = 0.25;
  EXPECT_DOUBLE_EQ(to_json("std_msgs/msg/Float64", d)["data"].asDouble(), 0.25);
  std_msgs::msg::Bool b;
  b.data = true;
  EXPECT_TRUE(to_json("std_msgs/msg/Bool", b)["data"].asBool());
  std_msgs::msg::String s;
  s.data = "hi";
  EXPECT_EQ(to_json("std_msgs/msg/String", s)["data"].asString(), "hi");
}

// A whole number may be written 3.0; that is still an integer.
TEST(IntrospectionJsonTest, IntegralFloatsAreAccepted)
{
  EXPECT_EQ(from_json<std_msgs::msg::Int32>("std_msgs/msg/Int32", R"({"data":3.0})").data, 3);
}

TEST(IntrospectionJsonTest, AbsentFieldsKeepTheirDefaults)
{
  const auto twist = from_json<geometry_msgs::msg::Twist>(
    "geometry_msgs/msg/Twist", R"({"linear":{"x":2.0}})");
  EXPECT_DOUBLE_EQ(twist.linear.x, 2.0);
  EXPECT_DOUBLE_EQ(twist.linear.y, 0.0);
  EXPECT_DOUBLE_EQ(twist.angular.z, 0.0);
  EXPECT_EQ(from_json<std_msgs::msg::Int32>("std_msgs/msg/Int32", "{}").data, 0);
}

// ---- A value that does not fit is refused, not altered ----
TEST(IntrospectionJsonTest, ValuesThatDoNotFitTheirFieldAreRefused)
{
  struct Case
  {
    std::string type;
    std::string json;
    std::string error;
  };
  const std::vector<Case> cases = {
    {"std_msgs/msg/UInt8", R"({"data":300})",
      "data: expected an integer from 0 to 255, got 300"},
    {"std_msgs/msg/UInt8", R"({"data":-1})", "data: expected an integer from 0 to 255, got -1"},
    {"std_msgs/msg/Int8", R"({"data":200})",
      "data: expected an integer from -128 to 127, got 200"},
    {"std_msgs/msg/Int16", R"({"data":40000})",
      "data: expected an integer from -32768 to 32767, got 40000"},
    {"std_msgs/msg/UInt16", R"({"data":-5})",
      "data: expected an integer from 0 to 65535, got -5"},
    {"std_msgs/msg/Int32", R"({"data":3000000000})",
      "data: expected an integer from -2147483648 to 2147483647, got 3000000000"},
    {"std_msgs/msg/UInt32", R"({"data":-1})",
      "data: expected an integer from 0 to 4294967295, got -1"},
    {"std_msgs/msg/Int64", R"({"data":9223372036854775808})",
      "data: expected an integer from -9223372036854775808 to 9223372036854775807, "
      "got 9223372036854775808"},
    {"std_msgs/msg/UInt64", R"({"data":-1})",
      "data: expected an integer from 0 to 18446744073709551615, got -1"},
    {"std_msgs/msg/Int32", R"({"data":1.7})",
      "data: expected an integer from -2147483648 to 2147483647, got 1.7"},
    {"std_msgs/msg/Int32", R"({"data":true})",
      "data: expected an integer from -2147483648 to 2147483647, got true"},
    {"std_msgs/msg/Int32", R"({"data":"5"})",
      "data: expected an integer from -2147483648 to 2147483647, got \"5\""},
    {"std_msgs/msg/Int32", R"({"data":null})",
      "data: expected an integer from -2147483648 to 2147483647, got null"},
    {"std_msgs/msg/Bool", R"({"data":1})", "data: expected a boolean, got 1"},
    {"std_msgs/msg/String", R"({"data":5})", "data: expected a string, got 5"},
    {"std_msgs/msg/Float64", R"({"data":"fast"})", "data: expected a number, got \"fast\""},
    {"std_msgs/msg/Float32", R"({"data":true})", "data: expected a number, got true"},
  };
  for (const auto & c : cases) {
    EXPECT_EQ(error_of(c.type, c.json), c.error) << c.type << " " << c.json;
  }
  EXPECT_EQ(
    error_of("std_msgs/msg/Float32", R"({"data":1e300})").rfind("data: out of range for a float32",
    0),
    0u);
}

// ---- Where it went wrong ----
TEST(IntrospectionJsonTest, ErrorsNameTheFieldTheyAreIn)
{
  EXPECT_EQ(
    error_of("geometry_msgs/msg/Twist", R"({"linear":{"x":"fast"}})"),
    "linear.x: expected a number, got \"fast\"");
  EXPECT_EQ(
    error_of("geometry_msgs/msg/Twist", R"({"linear":5})"),
    "linear: expected an object, got 5");
  EXPECT_EQ(
    error_of("geometry_msgs/msg/Twist", "[1]"), "expected an object, got [1]");
  EXPECT_EQ(error_of("geometry_msgs/msg/Twist", "5"), "expected an object, got 5");
}

TEST(IntrospectionJsonTest, AFieldTheMessageDoesNotHaveIsRefused)
{
  EXPECT_EQ(
    error_of("std_msgs/msg/Bool", R"({"dta":true})"), "dta: unknown field");
  EXPECT_EQ(
    error_of("geometry_msgs/msg/Twist", R"({"linear":{"x":1,"q":2}})"),
    "linear.q: unknown field");
  EXPECT_EQ(
    error_of("geometry_msgs/msg/Twist", R"({"linear":{"x":1},"angular":{"w":0}})"),
    "angular.w: unknown field");
}

// ---- Messages with no fields ----
// rosidl gives them one placeholder field, which is not part of the message.
TEST(IntrospectionJsonTest, AMessageWithNoFieldsIsAnEmptyObject)
{
  EXPECT_EQ(dump_json(to_json("std_msgs/msg/Empty", std_msgs::msg::Empty())), "{}");
  EXPECT_EQ(error_of("std_msgs/msg/Empty", "{}"), "");
  EXPECT_EQ(
    error_of("std_msgs/msg/Empty", R"({"structure_needs_at_least_one_member":0})"),
    "structure_needs_at_least_one_member: unknown field");
}

// Like nav2_msgs/srv/ClearEntireCostmap's response: {std_msgs/Empty response}.
TEST(IntrospectionJsonTest, AMessageWithNoFieldsInsideAnotherIsAnEmptyObject)
{
  struct Wrapper
  {
    std_msgs::msg::Empty response;
  };
  auto library = rclcpp::get_typesupport_library(
    "std_msgs/msg/Empty", "rosidl_typesupport_introspection_cpp");
  rosidl_typesupport_introspection_cpp::MessageMember field{};
  field.name_ = "response";
  field.type_id_ = rosidl_typesupport_introspection_cpp::ROS_TYPE_MESSAGE;
  field.members_ = rclcpp::get_message_typesupport_handle(
    "std_msgs/msg/Empty", "rosidl_typesupport_introspection_cpp", *library);
  field.offset_ = 0;
  rosidl_typesupport_introspection_cpp::MessageMembers wrapper{};
  wrapper.message_name_ = "Wrapper";
  wrapper.member_count_ = 1;
  wrapper.size_of_ = sizeof(Wrapper);
  wrapper.members_ = &field;

  Wrapper msg;
  EXPECT_EQ(dump_json(message_to_json(&wrapper, &msg)), R"({"response":{}})");
  EXPECT_NO_THROW(json_to_message(&wrapper, parse(R"({"response":{}})"), &msg));
}

// ---- Arrays ----
TEST(IntrospectionJsonTest, SequencesOfScalarsAndStringsRoundTrip)
{
  const auto joints = from_json<sensor_msgs::msg::JointState>(
    "sensor_msgs/msg/JointState", R"({"name":["a","b"],"position":[1.5,2]})");
  EXPECT_EQ(joints.name, (std::vector<std::string>{"a", "b"}));
  EXPECT_EQ(joints.position, (std::vector<double>{1.5, 2.0}));
  const Json::Value json = to_json("sensor_msgs/msg/JointState", joints);
  EXPECT_EQ(dump_json(json["name"]), R"(["a","b"])");
  EXPECT_EQ(dump_json(json["position"]), "[1.5,2.0]");
  EXPECT_EQ(dump_json(json["velocity"]), "[]");
}

TEST(IntrospectionJsonTest, SequencesOfMessagesRoundTrip)
{
  const auto poses = from_json<geometry_msgs::msg::PoseArray>(
    "geometry_msgs/msg/PoseArray",
    R"({"poses":[{"position":{"x":1}},{"orientation":{"w":1}}]})");
  ASSERT_EQ(poses.poses.size(), 2u);
  EXPECT_DOUBLE_EQ(poses.poses[0].position.x, 1.0);
  EXPECT_DOUBLE_EQ(poses.poses[1].orientation.w, 1.0);
  const Json::Value json = to_json("geometry_msgs/msg/PoseArray", poses);
  EXPECT_EQ(json["poses"].size(), 2u);
  EXPECT_DOUBLE_EQ(json["poses"][1]["orientation"]["w"].asDouble(), 1.0);
}

// The elements of a vector<bool> cannot be pointed to, so they are read and written by value.
TEST(IntrospectionJsonTest, BoolAndByteSequencesRoundTrip)
{
  const auto value = from_json<rcl_interfaces::msg::ParameterValue>(
    "rcl_interfaces/msg/ParameterValue",
    R"({"bool_array_value":[true,false,true],"byte_array_value":[0,255],
        "integer_array_value":[-1,2],"string_array_value":["x"]})");
  EXPECT_EQ(value.bool_array_value, (std::vector<bool>{true, false, true}));
  EXPECT_EQ(value.byte_array_value, (std::vector<uint8_t>{0, 255}));
  EXPECT_EQ(value.integer_array_value, (std::vector<int64_t>{-1, 2}));
  const Json::Value json = to_json("rcl_interfaces/msg/ParameterValue", value);
  EXPECT_EQ(dump_json(json["bool_array_value"]), "[true,false,true]");
  EXPECT_EQ(dump_json(json["byte_array_value"]), "[0,255]");
  EXPECT_EQ(
    error_of(
      "rcl_interfaces/msg/ParameterValue", R"({"bool_array_value":[true,1]})"),
    "bool_array_value[1]: expected a boolean, got 1");
}

TEST(IntrospectionJsonTest, ElementsThatDoNotFitAreRefusedWithTheirIndex)
{
  EXPECT_EQ(
    error_of(
      "sensor_msgs/msg/JointState", R"({"position":[1.5,"x"]})"),
    "position[1]: expected a number, got \"x\"");
  EXPECT_EQ(
    error_of(
      "geometry_msgs/msg/PoseArray", R"({"poses":[{},{"position":{"y":"up"}}]})"),
    "poses[1].position.y: expected a number, got \"up\"");
  EXPECT_EQ(
    error_of("sensor_msgs/msg/JointState", R"({"name":"a"})"),
    "name: expected an array, got \"a\"");
}

TEST(IntrospectionJsonTest, FixedSizeArraysTakeExactlyTheirSize)
{
  using Pose = geometry_msgs::msg::PoseWithCovariance;
  std::string thirty_six = "[0";
  for (int i = 1; i < 36; ++i) {
    thirty_six += "," + std::to_string(i);
  }
  thirty_six += "]";
  const auto pose = from_json<Pose>(
    "geometry_msgs/msg/PoseWithCovariance", R"({"covariance":)" + thirty_six + "}");
  EXPECT_DOUBLE_EQ(pose.covariance[35], 35.0);
  const Json::Value json = to_json("geometry_msgs/msg/PoseWithCovariance", pose);
  EXPECT_EQ(json["covariance"].size(), 36u);
  EXPECT_DOUBLE_EQ(json["covariance"][7].asDouble(), 7.0);

  EXPECT_EQ(
    error_of("geometry_msgs/msg/PoseWithCovariance", R"({"covariance":[1,2]})"),
    "covariance: expected exactly 36 elements, got 2");
  EXPECT_EQ(
    error_of(
      "geometry_msgs/msg/PoseWithCovariance", R"({"covariance":)" + thirty_six.insert(1, "9,9,") +
      "}"),
    "covariance: expected exactly 36 elements, got 38");
}

TEST(IntrospectionJsonTest, BoundedSequencesTakeAtMostTheirBound)
{
  using Descriptor = rcl_interfaces::msg::ParameterDescriptor;
  const auto one = from_json<Descriptor>(
    "rcl_interfaces/msg/ParameterDescriptor",
    R"({"floating_point_range":[{"from_value":0.5,"to_value":2.0}]})");
  ASSERT_EQ(one.floating_point_range.size(), 1u);
  EXPECT_DOUBLE_EQ(one.floating_point_range[0].to_value, 2.0);
  EXPECT_EQ(
    from_json<Descriptor>(
      "rcl_interfaces/msg/ParameterDescriptor", R"({"floating_point_range":[]})")
    .floating_point_range.size(), 0u);

  EXPECT_EQ(
    error_of(
      "rcl_interfaces/msg/ParameterDescriptor", R"({"floating_point_range":[{},{}]})"),
    "floating_point_range: expected at most 1 elements, got 2");
}

// ---- Types the walk cannot handle ----
TEST(IntrospectionJsonTest, WideStringsAreRefusedBothWays)
{
  example_interfaces::msg::WString msg;
  EXPECT_THROW(to_json("example_interfaces/msg/WString", msg), std::runtime_error);
  EXPECT_NE(
    error_of(
      "example_interfaces/msg/WString", R"({"data":"x"})").find("unsupported scalar type_id"),
    std::string::npos);
}
