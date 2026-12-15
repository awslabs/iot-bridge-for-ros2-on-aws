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

#ifndef AWS_IOT_BRIDGE__CONNECTION_NODE_HPP_
#define AWS_IOT_BRIDGE__CONNECTION_NODE_HPP_

#include "aws_iot_bridge/transport/transport.hpp"
#include "aws_iot_bridge/transport/transport_factory.hpp"
#include "rclcpp/rclcpp.hpp"

namespace aws_iot_bridge
{

/// The connection node (`/aws_iot_bridge/connection`): owns the process's
/// single AWS IoT connection — that is its only job. It holds the connection
/// parameters (iot_endpoint, thing_name, certificate/key/CA paths, port,
/// session_expiry_sec), carries the latched `/aws_iot_bridge/connected` topic, and
/// publishes the transport in the ConnectionRegistry where the bridge/utility
/// nodes pick it up.
///
/// Load exactly one per process, FIRST and unloaded last: the other nodes
/// throw on construction if no connection has been registered yet. The
/// package's executable creates one before the others.
class ConnectionNode : public rclcpp::Node
{
public:
  /// \throws TransportError if the connection parameters are invalid.
  explicit ConnectionNode(const rclcpp::NodeOptions & options = rclcpp::NodeOptions());
  ~ConnectionNode() override;

  /// As above, making the connection with \p factory (tests; an empty one
  /// means the real transport).
  ConnectionNode(const rclcpp::NodeOptions & options, transport::FactoryFn factory);

private:
  transport::Transport::SharedPtr transport_;
};

}  // namespace aws_iot_bridge

#endif  // AWS_IOT_BRIDGE__CONNECTION_NODE_HPP_
