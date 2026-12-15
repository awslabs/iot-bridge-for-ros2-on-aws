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

#include "aws_iot_bridge/common/commands_router.hpp"

#include <algorithm>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

#include "aws_iot_bridge/common/commands_client.hpp"
#include "aws_iot_bridge/common/json_util.hpp"
#include "json/json.h"
#include "rclcpp/logging.hpp"

namespace aws_iot_bridge
{
namespace common
{

using transport::Qos;

std::shared_ptr<CommandsRouter> CommandsRouter::for_transport(
  const transport::Transport::SharedPtr & transport, const std::string & thing_name)
{
  static std::mutex m;
  static std::map<const transport::Transport *, std::weak_ptr<CommandsRouter>> routers;
  std::lock_guard<std::mutex> lock(m);
  auto & slot = routers[transport.get()];
  auto router = slot.lock();
  if (!router) {
    router = std::make_shared<CommandsRouter>(transport, thing_name);
    slot = router;
  }
  return router;
}

CommandsRouter::CommandsRouter(
  transport::Transport::SharedPtr transport, const std::string & thing_name)
: transport_(std::move(transport)), base_(CommandsClient::base_topic(thing_name)),
  logger_(rclcpp::get_logger("aws_iot_bridge.commands"))
{
  subs_.push_back(
    transport_->subscribe(
      base_ + "/+/request/json", Qos::AtLeastOnce,
      [this](const std::string & topic, const std::string & payload) {
        handle_request(topic, payload);
      }));
  subs_.push_back(
    transport_->subscribe(
      base_ + "/+/response/accepted/json", Qos::AtLeastOnce,
      [this](const std::string & topic, const std::string &) {
        RCLCPP_DEBUG(logger_, "command response accepted: %s", topic.c_str());
      }));
  subs_.push_back(
    transport_->subscribe(
      base_ + "/+/response/rejected/json", Qos::AtLeastOnce,
      [this](const std::string & topic, const std::string & payload) {
        RCLCPP_WARN(
          logger_, "command response rejected (%s): %s", topic.c_str(), payload.c_str());
      }));
}

CommandsRouter::~CommandsRouter()
{
  for (const auto id : subs_) {
    transport_->unsubscribe(id);
  }
}

void CommandsRouter::add(CommandsClient * client)
{
  std::lock_guard<std::recursive_mutex> lock(mutex_);
  for (const auto & name : client->claims_) {
    for (const auto * other : clients_) {
      if (other->claims_.count(name)) {
        RCLCPP_WARN(
          logger_, "ros_service '%s' claimed by more than one node; first one wins",
          name.c_str());
      }
    }
  }
  clients_.push_back(client);
}

void CommandsRouter::remove(CommandsClient * client)
{
  std::lock_guard<std::recursive_mutex> lock(mutex_);
  clients_.erase(std::remove(clients_.begin(), clients_.end(), client), clients_.end());
}

std::string CommandsRouter::ros_service_of(const std::string & payload)
{
  Json::Value doc;
  std::string error;
  if (!parse_json(payload.empty() ? "{}" : payload, doc, error) || !doc.isObject() ||
    !doc["ros_service"].isString())
  {
    return "";
  }
  return doc["ros_service"].asString();
}

void CommandsRouter::handle_request(const std::string & topic, const std::string & payload)
{
  const std::string exec_id = CommandsClient::execution_id_from_request_topic(topic);
  if (exec_id.empty()) {
    return;
  }
  const std::string name = ros_service_of(payload);

  std::lock_guard<std::recursive_mutex> lock(mutex_);
  if (std::find(recent_.begin(), recent_.end(), exec_id) != recent_.end()) {
    RCLCPP_INFO(logger_, "command execution %s received again; ignored", exec_id.c_str());
    return;
  }
  recent_.push_back(exec_id);
  if (recent_.size() > kRecentExecutions) {
    recent_.pop_front();
  }
  CommandsClient * target = nullptr;
  for (auto * c : clients_) {
    if (!name.empty() && c->claims_.count(name)) {
      target = c;
      break;
    }
  }
  if (!target) {
    for (auto * c : clients_) {
      if (c->claims_.empty()) {
        target = c;
        break;
      }
    }
  }
  if (!target || !target->on_command_) {
    transport_->publish(
      CommandsClient::execution_response_topic(base_, exec_id),
      CommandsClient::failure_message(
        exec_id, "NOT_ALLOWLISTED", "no node of the bridge handles ros_service '" + name + "'"),
      Qos::AtLeastOnce);
    return;
  }
  target->on_command_(exec_id, payload);
}

}  // namespace common
}  // namespace aws_iot_bridge
