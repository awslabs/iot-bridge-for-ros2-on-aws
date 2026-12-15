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

#ifndef AWS_IOT_BRIDGE__COMMON__COMMANDS_ROUTER_HPP_
#define AWS_IOT_BRIDGE__COMMON__COMMANDS_ROUTER_HPP_

#include <cstddef>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "aws_iot_bridge/transport/transport.hpp"
#include "rclcpp/logger.hpp"

namespace aws_iot_bridge
{
namespace common
{

class CommandsClient;

/// Sends each AWS IoT Command execution to exactly one CommandsClient. There is
/// one router per transport: it owns the Commands subscriptions, which every
/// node handling Commands over that connection shares.
///
/// The request topic names the execution but not the Command, so the router
/// routes on the payload's `ros_service` string: to the client that claimed
/// that name (CommandsClient::claim()), else to the catch-all client (one that
/// claimed nothing: the services bridge), else it fails the execution with
/// NOT_ALLOWLISTED. A payload that is not a JSON object, or has no
/// `ros_service` string, goes to the catch-all, which says what is wrong with
/// it. An execution delivered again (MQTT QoS 1) within the last
/// kRecentExecutions is not routed again.
class CommandsRouter
{
public:
  /// The router of \p transport, made on first use and shared while any
  /// client holds it.
  static std::shared_ptr<CommandsRouter> for_transport(
    const transport::Transport::SharedPtr & transport, const std::string & thing_name);

  CommandsRouter(transport::Transport::SharedPtr transport, const std::string & thing_name);
  ~CommandsRouter();

  CommandsRouter(const CommandsRouter &) = delete;
  CommandsRouter & operator=(const CommandsRouter &) = delete;

  void add(CommandsClient * client);
  /// Waits for a handler in progress to return.
  void remove(CommandsClient * client);

  /// The payload's `ros_service` string, or "" if it has none.
  static std::string ros_service_of(const std::string & payload);

  static constexpr size_t kRecentExecutions = 10;

private:
  void handle_request(const std::string & topic, const std::string & payload);

  transport::Transport::SharedPtr transport_;
  std::string base_;  // $aws/commands/things/<thing>/executions
  rclcpp::Logger logger_;
  std::vector<transport::SubscriptionId> subs_;
  std::recursive_mutex mutex_;
  std::vector<CommandsClient *> clients_;
  std::deque<std::string> recent_;  // the latest execution IDs, oldest first
};

}  // namespace common
}  // namespace aws_iot_bridge

#endif  // AWS_IOT_BRIDGE__COMMON__COMMANDS_ROUTER_HPP_
