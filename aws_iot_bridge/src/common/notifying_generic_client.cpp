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

#include "aws_iot_bridge/common/notifying_generic_client.hpp"

#include <memory>
#include <string>
#include <utility>

namespace aws_iot_bridge
{
namespace common
{

std::shared_ptr<NotifyingGenericClient> NotifyingGenericClient::create(
  rclcpp::Node * node, const std::string & service_name, const std::string & service_type,
  std::function<void()> on_response)
{
  // What rclcpp::create_generic_client() does, with this class.
  rcl_client_options_t options = rcl_client_get_default_options();
  options.qos = rclcpp::ServicesQoS().get_rmw_qos_profile();
  auto client = std::make_shared<NotifyingGenericClient>(
    node->get_node_base_interface().get(), node->get_node_graph_interface(), service_name,
    service_type, options, std::move(on_response));
  node->get_node_services_interface()->add_client(
    std::static_pointer_cast<rclcpp::ClientBase>(client), nullptr);
  return client;
}

NotifyingGenericClient::NotifyingGenericClient(
  rclcpp::node_interfaces::NodeBaseInterface * node_base,
  rclcpp::node_interfaces::NodeGraphInterface::SharedPtr node_graph,
  const std::string & service_name, const std::string & service_type,
  rcl_client_options_t & client_options, std::function<void()> on_response)
: rclcpp::GenericClient(node_base, std::move(node_graph), service_name, service_type,
    client_options),
  on_response_(std::move(on_response))
{
}

void NotifyingGenericClient::handle_response(
  detail::GenericClientResponseArgs::RequestHeader request_header,
  detail::GenericClientResponseArgs::ResponsePtr response)
{
  rclcpp::GenericClient::handle_response(request_header, response);
  if (on_response_) {
    on_response_();
  }
}

}  // namespace common
}  // namespace aws_iot_bridge
