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

#ifndef AWS_IOT_BRIDGE__TRANSPORT__CONNECTION_STATUS_PUBLISHER_HPP_
#define AWS_IOT_BRIDGE__TRANSPORT__CONNECTION_STATUS_PUBLISHER_HPP_

#include <string>

#include "rclcpp/rclcpp.hpp"
#include "std_msgs/msg/bool.hpp"

namespace aws_iot_bridge
{
namespace transport
{

/// Publishes transport connectivity on a latched ROS topic.
///
/// Topic: "connected", RELATIVE to the publishing node's namespace — so with the
/// connection node at /aws_iot_bridge/connection it is /aws_iot_bridge/connected,
/// and under a pushed robot namespace /robot1/aws_iot_bridge/connected (each
/// robot's bridge reports its own status). Type: std_msgs/Bool. Durability:
/// transient_local (latched) with depth 1, so a late-joining subscriber
/// immediately receives the current state.
///
/// The transport library is never itself a node. It publishes via an
/// rclcpp::Node injected at construction — in practice the connection node
/// (/aws_iot_bridge/connection). This class holds a non-owning pointer to that
/// node and must not outlive it.
class ConnectionStatusPublisher
{
public:
  /// Namespace-relative topic name (resolves to <node namespace>/connected).
  static constexpr const char * kTopic = "connected";

  /// \param node     Node used to create the publisher. Must outlive this
  ///                 object. Not owned.
  /// \param initial  Initial connectivity state, published immediately.
  explicit ConnectionStatusPublisher(rclcpp::Node * node, bool initial = false);

  /// Publish \p connected. No-op (no message sent) if the value is unchanged
  /// since the last publish, so only genuine transitions hit the wire.
  void set(bool connected);

  /// Last published connectivity value.
  bool connected() const {return connected_;}

private:
  void publish();

  rclcpp::Publisher<std_msgs::msg::Bool>::SharedPtr pub_;
  bool connected_;
};

}  // namespace transport
}  // namespace aws_iot_bridge

#endif  // AWS_IOT_BRIDGE__TRANSPORT__CONNECTION_STATUS_PUBLISHER_HPP_
