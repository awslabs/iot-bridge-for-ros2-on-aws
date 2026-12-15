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

#ifndef AWS_IOT_BRIDGE__COMMON__COMMANDS_CLIENT_HPP_
#define AWS_IOT_BRIDGE__COMMON__COMMANDS_CLIENT_HPP_

#include <cstddef>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <utility>

#include "aws_iot_bridge/transport/transport.hpp"
#include "rclcpp/logger.hpp"

namespace aws_iot_bridge
{
namespace common
{

class CommandsRouter;

/// AWS IoT Commands client over the abstract Transport. For thing `T`:
///   request  (receive): $aws/commands/things/T/executions/+/request/json
///   response (publish): $aws/commands/things/T/executions/<id>/response/json
///   accepted/rejected (receive): .../executions/+/response/{accepted,rejected}/json
///
/// Every node handling Commands over one connection shares that connection's
/// CommandsRouter, which sends each execution to exactly one client by the
/// payload's `ros_service` (see CommandsRouter).
///
/// Handlers run on the TRANSPORT thread (hand work to the executor). The
/// destructor deregisters and waits for an in-flight handler to finish.
/// Response rejections (e.g. malformed result, execution already terminal) are
/// logged at WARN.
class CommandsClient
{
public:
  /// Handler for an incoming command: (execution_id, payload_json).
  using CommandHandler =
    std::function<void(const std::string & execution_id, const std::string & payload)>;

  CommandsClient(
    transport::Transport::SharedPtr transport,
    const std::string & thing_name,
    const rclcpp::Logger & logger = rclcpp::get_logger("aws_iot_bridge.commands"));
  ~CommandsClient();

  CommandsClient(const CommandsClient &) = delete;
  CommandsClient & operator=(const CommandsClient &) = delete;

  void on_command(CommandHandler cb) {on_command_ = std::move(cb);}

  /// Route here only executions whose payload's `ros_service` is one of
  /// \p ros_services. Without claims this client is the catch-all for every
  /// unclaimed execution. Call before subscribe().
  void claim(std::set<std::string> ros_services) {claims_ = std::move(ros_services);}

  /// Register with the transport's router (which subscribes on first use).
  void subscribe();

  /// The most AWS IoT Commands accepts for the values of an execution result,
  /// counted unescaped (measured: 32768 is accepted, 32769 rejected).
  static constexpr size_t kMaxResultBytes = 32768;
  /// The longest reason description AWS IoT Commands accepts (measured: 1024
  /// is accepted; 1025 is rejected and the execution is left unanswered).
  static constexpr size_t kMaxReasonBytes = 1024;

  /// Publish SUCCEEDED with \p result_json carried as result.response.S.
  /// \returns false, sending nothing, if \p result_json is over kMaxResultBytes
  /// or the message would be larger than an MQTT publish may be
  /// (transport::Transport::kMaxPayloadBytes).
  bool respond(const std::string & execution_id, const std::string & result_json);

  /// Publish FAILED with a reason. A description over kMaxReasonBytes is cut
  /// to fit.
  void fail(
    const std::string & execution_id,
    const std::string & reason_code,
    const std::string & reason_description);

  /// Publish FAILED with a reason and \p result_json carried as
  /// result.response.S. \returns false, sending nothing, if the result does
  /// not fit (as for respond()).
  bool fail(
    const std::string & execution_id,
    const std::string & reason_code,
    const std::string & reason_description,
    const std::string & result_json);

  /// Parse the execution id out of a request topic ("" if malformed).
  static std::string execution_id_from_request_topic(const std::string & topic);

  /// $aws/commands/things/<thing>/executions
  static std::string base_topic(const std::string & thing_name);
  static std::string execution_response_topic(
    const std::string & base, const std::string & execution_id);
  /// A FAILED response message (the description cut to kMaxReasonBytes).
  static std::string failure_message(
    const std::string & execution_id, const std::string & reason_code,
    const std::string & reason_description);

private:
  friend class CommandsRouter;

  std::string response_topic(const std::string & execution_id) const;

  transport::Transport::SharedPtr transport_;
  std::string thing_name_;
  rclcpp::Logger logger_;
  std::string base_;             // $aws/commands/things/T/executions

  CommandHandler on_command_;
  std::set<std::string> claims_;
  std::shared_ptr<CommandsRouter> router_;
};

}  // namespace common
}  // namespace aws_iot_bridge

#endif  // AWS_IOT_BRIDGE__COMMON__COMMANDS_CLIENT_HPP_
