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

#include <memory>
#include <string>

#include "aws_iot_bridge/common/parameter_descriptors.hpp"
#include "aws_iot_bridge/transport/direct_mqtt_client.hpp"
#include "rclcpp/rclcpp.hpp"

using aws_iot_bridge::transport::DirectMqttClient;

// The connection's settings come from the params file at start; nothing can
// change them afterwards (the parameters bridge, ros2 param set).
TEST(ParameterDescriptorsTest, TheConnectionsParametersAreReadOnlyOnceDeclared)
{
  auto node = std::make_shared<rclcpp::Node>(
    "connection", rclcpp::NodeOptions().parameter_overrides(
      {{"thing_name", "robot-7"}, {"iot_endpoint", "example-ats.iot.us-east-1.amazonaws.com"}}));
  const auto config = DirectMqttClient::config_from_parameters(node.get());
  EXPECT_EQ(config.thing_name, "robot-7") << "the params file still sets them";
  EXPECT_EQ(config.iot_endpoint, "example-ats.iot.us-east-1.amazonaws.com");
  for (const char * name : {"iot_endpoint", "thing_name", "certificate_file",
      "private_key_file", "root_ca_file"})
  {
    const auto result = node->set_parameter(rclcpp::Parameter(name, "/elsewhere"));
    EXPECT_FALSE(result.successful) << name;
    EXPECT_TRUE(node->describe_parameter(name).read_only) << name;
  }
  for (const char * name : {"port", "session_expiry_sec"}) {
    EXPECT_FALSE(node->set_parameter(rclcpp::Parameter(name, 1)).successful) << name;
  }
  EXPECT_EQ(node->get_parameter("thing_name").as_string(), "robot-7");
}

TEST(ParameterDescriptorsTest, ReadAtStartIsReadOnlyWithItsDescription)
{
  const auto descriptor = aws_iot_bridge::common::read_at_start("the allowlists file");
  EXPECT_TRUE(descriptor.read_only);
  EXPECT_EQ(descriptor.description, "the allowlists file");
}
