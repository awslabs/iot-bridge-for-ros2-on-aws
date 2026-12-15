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

#ifndef AWS_IOT_BRIDGE__TRANSPORT__TRANSPORT_FACTORY_HPP_
#define AWS_IOT_BRIDGE__TRANSPORT__TRANSPORT_FACTORY_HPP_

#include <functional>

#include "aws_iot_bridge/transport/connection_registry.hpp"
#include "rclcpp/rclcpp.hpp"

namespace aws_iot_bridge
{
namespace transport
{

/// Create the connection: Greengrass IPC under Greengrass, else direct MQTT. \p node is
/// the host handle: it carries the latched /aws_iot_bridge/connected publisher,
/// and for direct MQTT its parameters configure the connection. Under Greengrass
/// the runtime's connection is used, for the thing the runtime names
/// (AWS_IOT_THING_NAME); the connection parameters are not read. Called once per
/// process by the connection node (see ConnectionNode / connection_registry).
/// \throws TransportError while a transport it made is still in use (one
/// connection per process), on invalid configuration (direct MQTT: thing name,
/// endpoint, certificate or key missing, or unloadable), or if the Greengrass
/// runtime cannot be reached or lacks what the bridge needs.
///
/// \p build replaces what is built (tests pass one to run without the AWS SDK);
/// the one-connection-per-process check applies to it as well. Empty means the
/// real transport.
using FactoryFn = std::function<Connection(rclcpp::Node *)>;
Connection create(rclcpp::Node * node, const FactoryFn & build = FactoryFn());

}  // namespace transport
}  // namespace aws_iot_bridge

#endif  // AWS_IOT_BRIDGE__TRANSPORT__TRANSPORT_FACTORY_HPP_
