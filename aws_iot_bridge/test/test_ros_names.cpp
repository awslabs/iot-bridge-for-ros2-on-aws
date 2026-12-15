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

#include "aws_iot_bridge/common/ros_names.hpp"

using aws_iot_bridge::common::in_bridge_namespace;
using aws_iot_bridge::common::is_absolute_ros_name;

namespace
{
constexpr const char * kBridge = "/aws_iot_bridge";
}  // namespace

// The container's load_node/unload_node are in the namespace too, as are the
// parameter services of every bridge node.
TEST(RosNamesTest, AnythingInTheBridgesNamespaceIsTheBridge)
{
  for (const char * name : {
    "/aws_iot_bridge", "/aws_iot_bridge/container/_container/unload_node",
    "/aws_iot_bridge/container/_container/load_node",
    "/aws_iot_bridge/topics_bridge/set_parameters",
    "/aws_iot_bridge/services_bridge/set_logger_levels"})
  {
    EXPECT_TRUE(in_bridge_namespace(kBridge, name)) << name;
  }
}

TEST(RosNamesTest, OtherAbsoluteNamesAreNotTheBridge)
{
  EXPECT_FALSE(in_bridge_namespace(kBridge, "/aws_iot_bridge_other/get_parameters"));
  EXPECT_FALSE(in_bridge_namespace(kBridge, "/robot/aws_iot_bridge/x"));
  EXPECT_FALSE(in_bridge_namespace(kBridge, "/toggle"));
}

// A relative name resolves into the namespace of the node that calls it.
TEST(RosNamesTest, ARelativeNameIsTheBridge)
{
  for (const char * name : {"clear", "container/_container/unload_node", "~/set_parameters", ""}) {
    EXPECT_TRUE(in_bridge_namespace(kBridge, name)) << name;
  }
}

TEST(RosNamesTest, AbsoluteNamesAreSlashPartsOfLettersDigitsAndUnderscores)
{
  for (const char * name : {"/a", "/a/b_c", "/robot1/nav2"}) {
    EXPECT_TRUE(is_absolute_ros_name(name)) << name;
  }
  for (const char * name : {"", "a", "/", "/a/", "//a", "/a b", "/a-b", "~/a"}) {
    EXPECT_FALSE(is_absolute_ros_name(name)) << name;
  }
}
