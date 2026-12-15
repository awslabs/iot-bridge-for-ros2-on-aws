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

#include <string>
#include <vector>

#include "aws_iot_bridge/common/introspection_json_codec.hpp"
#include "geometry_msgs/msg/twist.hpp"
#include "json/json.h"
#include "rclcpp/serialization.hpp"
#include "sensor_msgs/msg/laser_scan.hpp"
#include "std_msgs/msg/float64_multi_array.hpp"
#include "std_msgs/msg/int32.hpp"
#include "std_msgs/msg/string.hpp"

using aws_iot_bridge::common::IntrospectionJsonCodec;

namespace
{

template<typename MsgT>
rclcpp::SerializedMessage serialize(const MsgT & msg)
{
  rclcpp::Serialization<MsgT> ser;
  rclcpp::SerializedMessage out;
  ser.serialize_message(&msg, &out);
  return out;
}

template<typename MsgT>
MsgT deserialize(const rclcpp::SerializedMessage & bytes)
{
  rclcpp::Serialization<MsgT> ser;
  MsgT out;
  ser.deserialize_message(&bytes, &out);
  return out;
}

Json::Value parse_json(const std::string & s)
{
  Json::Value v;
  Json::CharReaderBuilder b;
  std::string errs;
  const std::unique_ptr<Json::CharReader> r(b.newCharReader());
  EXPECT_TRUE(r->parse(s.data(), s.data() + s.size(), &v, &errs)) << errs;
  return v;
}

}  // namespace

// Scalar integer: encode produces JSON with the field; value matches.
TEST(IntrospectionJsonCodecTest, ScalarInt32)
{
  IntrospectionJsonCodec codec;
  std_msgs::msg::Int32 msg;
  msg.data = 42;

  const std::string json = codec.encode("std_msgs/msg/Int32", serialize(msg));
  const Json::Value v = parse_json(json);
  EXPECT_EQ(v["data"].asInt(), 42);
}

// String round-trip through encode -> decode.
TEST(IntrospectionJsonCodecTest, StringRoundTrip)
{
  IntrospectionJsonCodec codec;
  std_msgs::msg::String msg;
  msg.data = "hello world";

  const std::string json = codec.encode("std_msgs/msg/String", serialize(msg));
  EXPECT_EQ(parse_json(json)["data"].asString(), "hello world");

  const auto back = codec.decode("std_msgs/msg/String", json);
  EXPECT_EQ(deserialize<std_msgs::msg::String>(back).data, "hello world");
}

// Nested messages (Twist has linear/angular Vector3 of doubles).
TEST(IntrospectionJsonCodecTest, NestedTwistRoundTrip)
{
  IntrospectionJsonCodec codec;
  geometry_msgs::msg::Twist msg;
  msg.linear.x = 1.5;
  msg.linear.y = -2.0;
  msg.linear.z = 0.0;
  msg.angular.z = 0.75;

  const std::string json = codec.encode("geometry_msgs/msg/Twist", serialize(msg));
  const Json::Value v = parse_json(json);
  EXPECT_DOUBLE_EQ(v["linear"]["x"].asDouble(), 1.5);
  EXPECT_DOUBLE_EQ(v["linear"]["y"].asDouble(), -2.0);
  EXPECT_DOUBLE_EQ(v["angular"]["z"].asDouble(), 0.75);

  const auto back = deserialize<geometry_msgs::msg::Twist>(
    codec.decode("geometry_msgs/msg/Twist", json));
  EXPECT_DOUBLE_EQ(back.linear.x, 1.5);
  EXPECT_DOUBLE_EQ(back.linear.y, -2.0);
  EXPECT_DOUBLE_EQ(back.angular.z, 0.75);
}

// Dynamic sequence of doubles (Float64MultiArray.data).
TEST(IntrospectionJsonCodecTest, DoubleSequenceRoundTrip)
{
  IntrospectionJsonCodec codec;
  std_msgs::msg::Float64MultiArray msg;
  msg.data = {1.0, 2.5, -3.25, 4.0};

  const std::string json = codec.encode("std_msgs/msg/Float64MultiArray", serialize(msg));
  const Json::Value v = parse_json(json);
  ASSERT_TRUE(v["data"].isArray());
  ASSERT_EQ(v["data"].size(), 4u);
  EXPECT_DOUBLE_EQ(v["data"][2].asDouble(), -3.25);

  const auto back = deserialize<std_msgs::msg::Float64MultiArray>(
    codec.decode("std_msgs/msg/Float64MultiArray", json));
  ASSERT_EQ(back.data.size(), 4u);
  EXPECT_DOUBLE_EQ(back.data[0], 1.0);
  EXPECT_DOUBLE_EQ(back.data[2], -3.25);
  EXPECT_DOUBLE_EQ(back.data[3], 4.0);
}

// Mixed message with a nested header, scalars, and a float32 sequence.
TEST(IntrospectionJsonCodecTest, LaserScanRoundTrip)
{
  IntrospectionJsonCodec codec;
  sensor_msgs::msg::LaserScan msg;
  msg.header.frame_id = "laser";
  msg.header.stamp.sec = 123;
  msg.header.stamp.nanosec = 456u;
  msg.angle_min = -1.57f;
  msg.angle_max = 1.57f;
  msg.ranges = {0.1f, 0.2f, 0.3f};
  msg.intensities = {10.0f, 20.0f};

  const std::string json = codec.encode("sensor_msgs/msg/LaserScan", serialize(msg));
  const Json::Value v = parse_json(json);
  EXPECT_EQ(v["header"]["frame_id"].asString(), "laser");
  EXPECT_EQ(v["header"]["stamp"]["sec"].asInt(), 123);
  EXPECT_EQ(v["header"]["stamp"]["nanosec"].asUInt(), 456u);
  ASSERT_EQ(v["ranges"].size(), 3u);
  EXPECT_FLOAT_EQ(static_cast<float>(v["ranges"][1].asDouble()), 0.2f);

  const auto back = deserialize<sensor_msgs::msg::LaserScan>(
    codec.decode("sensor_msgs/msg/LaserScan", json));
  EXPECT_EQ(back.header.frame_id, "laser");
  EXPECT_EQ(back.header.stamp.sec, 123);
  EXPECT_EQ(back.header.stamp.nanosec, 456u);
  ASSERT_EQ(back.ranges.size(), 3u);
  EXPECT_FLOAT_EQ(back.ranges[2], 0.3f);
  ASSERT_EQ(back.intensities.size(), 2u);
  EXPECT_FLOAT_EQ(back.intensities[0], 10.0f);
}

// Unknown type name surfaces as a thrown exception (not a crash).
TEST(IntrospectionJsonCodecTest, UnknownTypeThrows)
{
  IntrospectionJsonCodec codec;
  std_msgs::msg::Int32 msg;
  msg.data = 1;
  EXPECT_THROW(
    codec.encode("no_such_pkg/msg/Nope", serialize(msg)),
    std::exception);
}

// A payload that is not JSON, or does not fit the type, is refused with why.
TEST(IntrospectionJsonCodecTest, DecodeRefusesPayloadsThatAreNotTheType)
{
  IntrospectionJsonCodec codec;
  const auto message_of = [&](const std::string & payload) {
      try {
        codec.decode("std_msgs/msg/Int32", payload);
      } catch (const std::runtime_error & e) {
        return std::string(e.what());
      }
      return std::string();
    };
  EXPECT_NE(message_of("not json").find("JSON parse failed"), std::string::npos);
  EXPECT_EQ(message_of(R"({"data":"x"})").find("data: expected an integer"), 0u);
  EXPECT_EQ(message_of(R"({"dta":1})"), "dta: unknown field");
}

// Bytes that are not a serialized message of the type are refused.
TEST(IntrospectionJsonCodecTest, EncodeRefusesBytesThatAreNotTheType)
{
  IntrospectionJsonCodec codec;
  rclcpp::SerializedMessage garbage(2);
  garbage.get_rcl_serialized_message().buffer[0] = 0xff;
  garbage.get_rcl_serialized_message().buffer[1] = 0xff;
  garbage.get_rcl_serialized_message().buffer_length = 2;
  EXPECT_THROW(codec.encode("std_msgs/msg/String", garbage), std::runtime_error);
}
