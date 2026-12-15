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

#include "aws_iot_bridge/common/commands_client.hpp"

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "aws_iot_bridge/common/commands_router.hpp"
#include "aws_iot_bridge/common/json_util.hpp"
#include "json/json.h"
#include "rclcpp/logging.hpp"

namespace aws_iot_bridge
{
namespace common
{

using transport::Qos;

namespace
{
std::vector<std::string> split(const std::string & s, char delim)
{
  std::vector<std::string> out;
  std::string cur;
  for (char c : s) {
    if (c == delim) {
      out.push_back(cur);
      cur.clear();
    } else {
      cur.push_back(c);
    }
  }
  out.push_back(cur);
  return out;
}

// \p s cut to at most \p max bytes, not inside a UTF-8 character.
std::string cut_utf8(const std::string & s, size_t max)
{
  if (s.size() <= max) {
    return s;
  }
  size_t end = max;
  while (end > 0 && (static_cast<unsigned char>(s[end]) & 0xC0) == 0x80) {
    --end;  // s[end] continues a character: cut before that character
  }
  return s.substr(0, end);
}

Json::Value failed_doc(
  const std::string & execution_id, const std::string & code, const std::string & description)
{
  Json::Value reason(Json::objectValue);
  reason["reasonCode"] = code;
  reason["reasonDescription"] = cut_utf8(description, CommandsClient::kMaxReasonBytes);
  Json::Value doc(Json::objectValue);
  doc["executionId"] = execution_id;
  doc["status"] = "FAILED";
  doc["statusReason"] = reason;
  return doc;
}
}  // namespace

CommandsClient::CommandsClient(
  transport::Transport::SharedPtr transport, const std::string & thing_name,
  const rclcpp::Logger & logger)
: transport_(std::move(transport)), thing_name_(thing_name), logger_(logger)
{
  base_ = base_topic(thing_name_);
}

CommandsClient::~CommandsClient()
{
  if (router_) {
    router_->remove(this);
  }
}

std::string CommandsClient::base_topic(const std::string & thing_name)
{
  return "$aws/commands/things/" + thing_name + "/executions";
}

std::string CommandsClient::execution_response_topic(
  const std::string & base, const std::string & execution_id)
{
  return base + "/" + execution_id + "/response/json";
}

std::string CommandsClient::failure_message(
  const std::string & execution_id, const std::string & reason_code,
  const std::string & reason_description)
{
  return dump_json(failed_doc(execution_id, reason_code, reason_description));
}

std::string CommandsClient::execution_id_from_request_topic(const std::string & topic)
{
  // $aws/commands/things/<thing>/executions/<execId>/request/json
  const auto t = split(topic, '/');
  if (t.size() < 7) {
    return "";
  }
  for (size_t i = 0; i + 1 < t.size(); ++i) {
    if (t[i] == "executions") {
      return t[i + 1];
    }
  }
  return "";
}

std::string CommandsClient::response_topic(const std::string & execution_id) const
{
  return execution_response_topic(base_, execution_id);
}

void CommandsClient::subscribe()
{
  if (router_) {
    return;
  }
  router_ = CommandsRouter::for_transport(transport_, thing_name_);
  router_->add(this);
}

namespace
{
// \p doc with \p result_json added as result.response.S, as a message; "" if
// it does not fit.
std::string with_result(Json::Value doc, const std::string & result_json)
{
  if (result_json.size() > CommandsClient::kMaxResultBytes) {
    return "";  // AWS would reject it and the execution would time out
  }
  // `result` is a map of key -> typed value ({"S"|"B"|"BIN": ...}); an
  // arbitrary ROS response doesn't fit that flat schema, so the whole response
  // JSON travels as one string entry: result.response.S.
  Json::Value s(Json::objectValue);
  s["S"] = result_json;
  Json::Value result(Json::objectValue);
  result["response"] = s;
  doc["result"] = result;
  // As a string the JSON is escaped (each " becomes \"), so the message can be
  // much larger than result_json.
  std::string message = dump_json(doc);
  if (message.size() > transport::Transport::kMaxPayloadBytes) {
    return "";
  }
  return message;
}
}  // namespace

bool CommandsClient::respond(
  const std::string & execution_id, const std::string & result_json)
{
  Json::Value doc(Json::objectValue);
  doc["executionId"] = execution_id;
  doc["status"] = "SUCCEEDED";
  const std::string message = with_result(doc, result_json);
  if (message.empty()) {
    return false;
  }
  transport_->publish(response_topic(execution_id), message, Qos::AtLeastOnce);
  return true;
}

void CommandsClient::fail(
  const std::string & execution_id,
  const std::string & reason_code,
  const std::string & reason_description)
{
  RCLCPP_WARN(
    logger_, "command execution %s FAILED: %s (%s)", execution_id.c_str(),
    reason_code.c_str(), reason_description.c_str());
  transport_->publish(
    response_topic(execution_id),
    failure_message(execution_id, reason_code, reason_description), Qos::AtLeastOnce);
}

bool CommandsClient::fail(
  const std::string & execution_id,
  const std::string & reason_code,
  const std::string & reason_description,
  const std::string & result_json)
{
  const std::string message =
    with_result(failed_doc(execution_id, reason_code, reason_description), result_json);
  if (message.empty()) {
    return false;
  }
  RCLCPP_WARN(
    logger_, "command execution %s FAILED: %s (%s)", execution_id.c_str(),
    reason_code.c_str(), reason_description.c_str());
  transport_->publish(response_topic(execution_id), message, Qos::AtLeastOnce);
  return true;
}

}  // namespace common
}  // namespace aws_iot_bridge
