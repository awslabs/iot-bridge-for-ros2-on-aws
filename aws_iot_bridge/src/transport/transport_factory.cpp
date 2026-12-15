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

#include "aws_iot_bridge/transport/transport_factory.hpp"

#include <cstdlib>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

#include "aws_iot_bridge/transport/direct_mqtt_client.hpp"
#include "aws_iot_bridge/transport/greengrass_ipc_client.hpp"
#include "aws_iot_bridge/transport/mqtt_transport.hpp"
#include "aws_iot_bridge/transport/transport_error.hpp"

namespace aws_iot_bridge
{
namespace transport
{

namespace
{
// Greengrass sets this env var for component processes.
bool running_under_greengrass()
{
  return std::getenv("AWS_GG_NUCLEUS_DOMAIN_SOCKET_FILEPATH_FOR_COMPONENT") != nullptr;
}

std::mutex & factory_mutex()
{
  static std::mutex m;
  return m;
}

// The last transport create() made. Nodes other than the connection node hold
// it too, so it can outlive the connection node.
std::weak_ptr<Transport> & live_transport()
{
  static std::weak_ptr<Transport> transport;
  return transport;
}

// ROS ignores a params-file entry that the node does not declare, so a misspelt optional
// parameter would silently keep its default: say so. allowlists_file is read by the other
// nodes of the process (the launch file sets it on all of them), qos_overrides.* by publishers.
void warn_about_unknown_parameters(rclcpp::Node * node)
{
  for (const auto & entry : node->get_node_parameters_interface()->get_parameter_overrides()) {
    const std::string & name = entry.first;
    if (node->has_parameter(name) || name == "allowlists_file" ||
      name.rfind("qos_overrides.", 0) == 0)
    {
      continue;
    }
    RCLCPP_WARN(
      node->get_logger(),
      "'%s' is not a parameter of the connection node and is ignored (its parameters: "
      "iot_endpoint, thing_name, certificate_file, private_key_file, root_ca_file, port, "
      "session_expiry_sec)", name.c_str());
  }
}

Connection build(rclcpp::Node * node)
{
  if (running_under_greengrass()) {
    const char * thing_name = std::getenv("AWS_IOT_THING_NAME");
    if (thing_name == nullptr || *thing_name == '\0') {
      // Every reserved topic is $aws/things/<thing>/...; fail fast.
      throw TransportError(
              "Greengrass transport: AWS_IOT_THING_NAME is not set (the Greengrass runtime "
              "sets it for the components it runs)");
    }
    RCLCPP_INFO(
      node->get_logger(), "transport: Greengrass IPC (the Greengrass runtime's connection)");
    return {
      std::make_shared<MqttTransport>(node, std::make_unique<GreengrassIpcClient>()),
      thing_name};
  }

  const auto config = DirectMqttClient::config_from_parameters(node);
  warn_about_unknown_parameters(node);
  if (config.thing_name.empty()) {
    // Every reserved topic is $aws/things/<thing>/...; fail fast.
    throw TransportError("direct MQTT transport: thing_name parameter is required");
  }
  // Without the root CA the TLS handshake fails at every connect: refuse at start instead.
  if (config.iot_endpoint.empty() || config.certificate_file.empty() ||
    config.private_key_file.empty() || config.root_ca_file.empty())
  {
    throw TransportError(
            "direct MQTT transport: iot_endpoint, certificate_file, "
            "private_key_file and root_ca_file are required");
  }
  RCLCPP_INFO(
    node->get_logger(), "transport: direct MQTT to %s:%d", config.iot_endpoint.c_str(),
    static_cast<int>(config.port));
  return {
    std::make_shared<MqttTransport>(node, std::make_unique<DirectMqttClient>(config)),
    config.thing_name};
}
}  // namespace

Connection create(rclcpp::Node * node, const FactoryFn & build_fn)
{
  std::lock_guard<std::mutex> lock(factory_mutex());
  if (!live_transport().expired()) {
    // One connection per process: a second one would use the same thing name
    // (for direct MQTT the MQTT client ID, so AWS IoT would keep dropping one of
    // the two), and the SDK's runtime allows one client at a time.
    throw TransportError(
            "this process already has an AWS IoT connection: load "
            "aws_iot_bridge::ConnectionNode once, and the bridge nodes share it");
  }
  Connection connection = build_fn ? build_fn(node) : build(node);
  live_transport() = connection.transport;
  return connection;
}

}  // namespace transport
}  // namespace aws_iot_bridge
