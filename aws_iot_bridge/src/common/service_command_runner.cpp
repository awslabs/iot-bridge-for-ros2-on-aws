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

#include "aws_iot_bridge/common/service_command_runner.hpp"

#include <algorithm>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "aws_iot_bridge/common/json_util.hpp"
#include "aws_iot_bridge/common/ros_names.hpp"
#include "aws_iot_bridge/common/s3_presigned_url.hpp"
#include "rclcpp/logging.hpp"

namespace aws_iot_bridge
{
namespace common
{

ServiceCommandRunner::ServiceCommandRunner(
  Effects effects, std::vector<Mapping> allowlist, rclcpp::Logger logger)
: effects_(std::move(effects)), logger_(std::move(logger)), allowlist_(std::move(allowlist))
{
}

const ServiceCommandRunner::Mapping * ServiceCommandRunner::match(
  const std::string & ros_service) const
{
  for (const auto & m : allowlist_) {
    if (m.ros_service == ros_service) {
      return &m;
    }
  }
  return nullptr;
}

void ServiceCommandRunner::received(
  const std::string & execution_id, const std::string & payload, Clock::time_point now)
{
  // The payload is not logged: it may carry a presigned URL.
  Json::Value doc;
  std::string error;
  if (!parse_json(payload.empty() ? "{}" : payload, doc, error) || !doc.isObject()) {
    effects_.fail(execution_id, "BAD_PAYLOAD", "payload is not a JSON object");
    return;
  }
  const std::string unexpected =
    unexpected_key(doc, {"ros_service", "request", "response_s3_presigned_url"});
  if (!unexpected.empty()) {
    effects_.fail(execution_id, "BAD_PAYLOAD", "unexpected key '" + unexpected + "'");
    return;
  }
  if (!doc.isMember("ros_service")) {
    effects_.fail(execution_id, "MISSING_ROS_SERVICE", "payload has no 'ros_service'");
    return;
  }
  for (const char * field : {"ros_service", "response_s3_presigned_url"}) {
    if (doc.isMember(field) && !doc[field].isString()) {
      effects_.fail(execution_id, "BAD_PAYLOAD", std::string("'") + field + "' must be a string");
      return;
    }
  }
  if (doc.isMember("request") && !doc["request"].isObject()) {
    effects_.fail(execution_id, "BAD_PAYLOAD", "'request' must be an object");
    return;
  }

  const std::string service = doc["ros_service"].asString();
  const Mapping * mapping = match(service);
  if (!mapping) {
    effects_.fail(
      execution_id, "NOT_ALLOWLISTED", "ros_service '" + service + "' is not allowlisted");
    return;
  }

  Pending pending;
  pending.timeout_sec = mapping->timeout_sec;
  pending.upload_url = doc.get("response_s3_presigned_url", "").asString();
  if (doc.isMember("response_s3_presigned_url")) {
    error = check_s3_presigned_url(pending.upload_url);
    if (!error.empty()) {
      effects_.fail(execution_id, "BAD_PAYLOAD", "'response_s3_presigned_url': " + error);
      return;
    }
  }
  Call & call = pending.call;
  call.execution_id = execution_id;
  call.ros_type = mapping->ros_type;
  call.service_path = service;
  call.request = doc.isMember("request") ? doc["request"] : Json::Value(Json::objectValue);

  bool bad_payload = false;
  error = effects_.prepare(call, bad_payload);
  if (!error.empty()) {
    // A request that does not fit the type is the caller's mistake: the FAILED
    // warning says why.
    if (!bad_payload) {
      RCLCPP_ERROR(logger_, "call to %s failed: %s", service.c_str(), error.c_str());
    }
    effects_.fail(execution_id, bad_payload ? "BAD_PAYLOAD" : "BRIDGE_ERROR", error);
    return;
  }
  // The service has timeout_sec to appear, then timeout_sec to answer.
  pending.deadline = now + std::chrono::seconds(pending.timeout_sec);
  calls_.push_back(std::move(pending));
}

std::optional<ServiceCommandRunner::Clock::time_point> ServiceCommandRunner::next_deadline() const
{
  std::optional<Clock::time_point> earliest;
  for (const auto & pending : calls_) {
    const auto due =
      pending.send_at ? std::min(*pending.send_at, pending.deadline) : pending.deadline;
    if (!earliest || due < *earliest) {
      earliest = due;
    }
  }
  return earliest;
}

void ServiceCommandRunner::tick(Clock::time_point now)
{
  for (auto it = calls_.begin(); it != calls_.end(); ) {
    bool done = true;
    try {
      done = step(*it, now);
    } catch (const std::exception & e) {
      // Ended here: left in place, it would fail the same way on every tick.
      const std::string & id = it->call.execution_id;
      RCLCPP_ERROR(logger_, "command execution %s failed: %s", id.c_str(), e.what());
      try {
        effects_.fail(id, "BRIDGE_ERROR", e.what());
      } catch (const std::exception & ignored) {
        (void)ignored;  // AWS times the execution out
      }
    }
    if (done) {
      effects_.abandon(it->call.execution_id);
      it = calls_.erase(it);
    } else {
      ++it;
    }
  }
}

bool ServiceCommandRunner::step(Pending & pending, Clock::time_point now)
{
  const std::string & id = pending.call.execution_id;
  if (!pending.sent) {
    const auto ready_since = effects_.service_ready_since(id);
    pending.send_at.reset();
    if (!ready_since) {
      if (now >= pending.deadline) {
        effects_.fail(
          id, "SERVICE_UNAVAILABLE", "ROS service not available: " + pending.call.service_path);
        return true;
      }
      return false;
    }
    // Ready, but maybe only just: wait until it has been for kServiceSettle
    // (past the deadline too; it is there).
    if (now < *ready_since + kServiceSettle) {
      pending.send_at = *ready_since + kServiceSettle;
      return false;
    }
    const std::string error = effects_.send(id);
    if (!error.empty()) {
      RCLCPP_ERROR(
        logger_, "call to %s failed: %s", pending.call.service_path.c_str(), error.c_str());
      effects_.fail(id, "BRIDGE_ERROR", error);
      return true;
    }
    pending.sent = true;
    pending.deadline = now + std::chrono::seconds(pending.timeout_sec);
    return false;
  }
  if (effects_.response_ready(id)) {
    return answer(pending);
  }
  if (now >= pending.deadline) {
    effects_.fail(id, "TIMEOUT", "ROS service call timed out");
    return true;
  }
  return false;
}

bool ServiceCommandRunner::answer(Pending & pending)
{
  const std::string & id = pending.call.execution_id;
  const std::string & service = pending.call.service_path;
  std::string message;
  if (effects_.service_failed(id, message)) {
    const std::string reason =
      message.empty() ? service + " answered success: false" : message;
    std::string json;
    if (!effects_.response_json(id, json).empty() ||
      !effects_.fail_with_result(id, "SERVICE_REPORTED_FAILURE", reason, json))
    {
      effects_.fail(id, "SERVICE_REPORTED_FAILURE", reason);  // without the response
    }
    return true;
  }
  if (!pending.upload_url.empty()) {
    effects_.upload(id, pending.upload_url);  // answered by upload_done()
    return true;
  }
  std::string json;
  const std::string error = effects_.response_json(id, json);
  if (!error.empty()) {
    RCLCPP_ERROR(logger_, "call to %s failed: %s", service.c_str(), error.c_str());
    effects_.fail(id, "BRIDGE_ERROR", error);
    return true;
  }
  if (!effects_.respond(id, json)) {
    effects_.fail(
      id, "RESPONSE_TOO_LARGE", "response is " + std::to_string(json.size()) +
      " bytes of JSON, too large for the execution result; supply response_s3_presigned_url "
      "for the S3 return path");
    return true;
  }
  RCLCPP_INFO(logger_, "call to %s (%s) SUCCEEDED", service.c_str(), id.c_str());
  return true;
}

void ServiceCommandRunner::upload_done(
  const std::string & execution_id, bool ok, const std::string & error, size_t bytes)
{
  if (!ok) {
    effects_.fail(execution_id, "UPLOAD_FAILED", error);
    return;
  }
  effects_.respond(execution_id, "{\"uploaded\":true,\"bytes\":" + std::to_string(bytes) + "}");
}

std::vector<ServiceCommandRunner::Mapping> parse_services_allowlist(
  const Json::Value & allowlist, const std::string & bridge_namespace,
  std::vector<std::string> & warnings)
{
  std::vector<ServiceCommandRunner::Mapping> mappings;
  if (!allowlist.isArray()) {
    return mappings;
  }
  std::set<std::string> listed;
  for (const auto & e : allowlist) {
    if (!e.isObject() || !e["ros_service"].isString() || e["ros_service"].asString().empty()) {
      warnings.push_back("skipping an allowlist entry without a \"ros_service\" string");
      continue;
    }
    ServiceCommandRunner::Mapping m;
    m.ros_service = e["ros_service"].asString();
    const std::string skipped = "ros_service " + m.ros_service + ": skipped; ";
    const std::string unexpected = unexpected_key(e, {"ros_service", "ros_type", "timeout_sec"});
    if (!unexpected.empty()) {
      warnings.push_back(skipped + "unexpected key \"" + unexpected + "\"");
      continue;
    }
    if (!listed.insert(m.ros_service).second) {
      warnings.push_back(skipped + "listed twice, the earlier entry applies");
      continue;
    }
    if (!e["ros_type"].isString() || e["ros_type"].asString().empty()) {
      warnings.push_back(skipped + "\"ros_type\" must be a string");
      continue;
    }
    m.ros_type = e["ros_type"].asString();
    if (e.isMember("timeout_sec")) {
      if (!e["timeout_sec"].isInt() || e["timeout_sec"].asInt() <= 0) {
        warnings.push_back(skipped + "\"timeout_sec\" must be a positive integer");
        continue;
      }
      m.timeout_sec = e["timeout_sec"].asInt();
    }
    if (in_bridge_namespace(bridge_namespace, m.ros_service)) {
      warnings.push_back(
        "refusing ros_service " + m.ros_service + ": a service in the bridge's namespace " +
        bridge_namespace + " (or a relative name, which resolves into it) could disable the "
        "bridge");
      continue;
    }
    if (!is_absolute_ros_name(m.ros_service)) {
      warnings.push_back(
        skipped + "must be an absolute name of letters, digits, underscores and /");
      continue;
    }
    mappings.push_back(m);
  }
  return mappings;
}

}  // namespace common
}  // namespace aws_iot_bridge
