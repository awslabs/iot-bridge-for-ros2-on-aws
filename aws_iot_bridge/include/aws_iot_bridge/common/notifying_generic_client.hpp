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

#ifndef AWS_IOT_BRIDGE__COMMON__NOTIFYING_GENERIC_CLIENT_HPP_
#define AWS_IOT_BRIDGE__COMMON__NOTIFYING_GENERIC_CLIENT_HPP_

#include <functional>
#include <memory>
#include <string>

#include "rclcpp/rclcpp.hpp"

namespace aws_iot_bridge
{
namespace common
{

/// An rclcpp::GenericClient that also says when a response has arrived. In
/// Jazzy a generic client only completes the future that async_send_request()
/// returned, so its owner would have to poll it. The executor hands each
/// response to handle_response() on its own thread: this completes the future
/// as usual, then calls \p on_response. That runs inside the client's own
/// callback, so it must not destroy the client (post the work instead).
namespace detail
{
// The parameter types of rclcpp::GenericClient::handle_response(), which
// changed between distributions (by value in Jazzy, by const reference in
// Lyrical), so the override below matches whichever rclcpp it is built with.
template<typename>
struct HandleResponseArgs;
template<typename Class, typename Header, typename Response>
struct HandleResponseArgs<void (Class::*)(Header, Response)>
{
  using RequestHeader = Header;
  using ResponsePtr = Response;
};
using GenericClientResponseArgs =
  HandleResponseArgs<decltype(&rclcpp::GenericClient::handle_response)>;
}  // namespace detail

class NotifyingGenericClient : public rclcpp::GenericClient
{
public:
  /// Like rclcpp::create_generic_client(): a client for \p service_name of
  /// \p service_type in \p node's default callback group, with the default
  /// services QoS.
  static std::shared_ptr<NotifyingGenericClient> create(
    rclcpp::Node * node, const std::string & service_name, const std::string & service_type,
    std::function<void()> on_response);

  NotifyingGenericClient(
    rclcpp::node_interfaces::NodeBaseInterface * node_base,
    rclcpp::node_interfaces::NodeGraphInterface::SharedPtr node_graph,
    const std::string & service_name, const std::string & service_type,
    rcl_client_options_t & client_options, std::function<void()> on_response);

  void handle_response(
    detail::GenericClientResponseArgs::RequestHeader request_header,
    detail::GenericClientResponseArgs::ResponsePtr response) override;

private:
  std::function<void()> on_response_;
};

}  // namespace common
}  // namespace aws_iot_bridge

#endif  // AWS_IOT_BRIDGE__COMMON__NOTIFYING_GENERIC_CLIENT_HPP_
