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

#include "aws_iot_bridge/connection_node.hpp"

#include "aws_iot_bridge/node_names.hpp"
#include "aws_iot_bridge/version.hpp"
#include "aws_iot_bridge/transport/connection_registry.hpp"
#include "aws_iot_bridge/transport/transport_factory.hpp"

namespace aws_iot_bridge
{

ConnectionNode::ConnectionNode(const rclcpp::NodeOptions & options)
: ConnectionNode(options, transport::FactoryFn())
{
}

ConnectionNode::ConnectionNode(const rclcpp::NodeOptions & options, transport::FactoryFn factory)
: rclcpp::Node("connection", kNodeNamespace, options)
{
  const auto connection = transport::create(this, factory);
  transport_ = connection.transport;
  transport::ConnectionRegistry::set(transport_, connection.thing_name);
  RCLCPP_INFO(
    get_logger(), "aws_iot_bridge %s: connection node ready (thing '%s')", kVersion,
    connection.thing_name.c_str());
}

ConnectionNode::~ConnectionNode()
{
  transport::ConnectionRegistry::clear();
}

}  // namespace aws_iot_bridge

#include "rclcpp_components/register_node_macro.hpp"
RCLCPP_COMPONENTS_REGISTER_NODE(aws_iot_bridge::ConnectionNode)
