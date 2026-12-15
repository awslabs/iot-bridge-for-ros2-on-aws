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

#include "aws_iot_bridge/transport/connection_status_publisher.hpp"

namespace aws_iot_bridge
{
namespace transport
{

ConnectionStatusPublisher::ConnectionStatusPublisher(rclcpp::Node * node, bool initial)
: connected_(initial)
{
  // Latched (transient_local) with depth 1 so late subscribers get the current
  // value on connect. reliable because connectivity state must not be dropped.
  rclcpp::QoS qos(rclcpp::KeepLast(1));
  qos.transient_local().reliable();
  pub_ = node->create_publisher<std_msgs::msg::Bool>(kTopic, qos);
  publish();
}

void ConnectionStatusPublisher::set(bool connected)
{
  if (connected == connected_) {
    return;  // Only genuine transitions hit the wire.
  }
  connected_ = connected;
  publish();
}

void ConnectionStatusPublisher::publish()
{
  std_msgs::msg::Bool msg;
  msg.data = connected_;
  pub_->publish(msg);
}

}  // namespace transport
}  // namespace aws_iot_bridge
