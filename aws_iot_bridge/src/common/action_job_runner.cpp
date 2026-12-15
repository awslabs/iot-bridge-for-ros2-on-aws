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

#include "aws_iot_bridge/common/action_job_runner.hpp"

#include <cinttypes>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "aws_iot_bridge/common/json_util.hpp"
#include "aws_iot_bridge/common/s3_presigned_url.hpp"
#include "rclcpp/logging.hpp"

namespace aws_iot_bridge
{
namespace common
{

ActionJobRunner::ActionJobRunner(
  Effects effects, std::map<std::string, Mapping> allowlist, rclcpp::Logger logger,
  std::chrono::milliseconds feedback_period, std::chrono::milliseconds cancel_timeout)
: effects_(std::move(effects)), logger_(std::move(logger)), allowlist_(std::move(allowlist)),
  feedback_period_(feedback_period), cancel_timeout_(cancel_timeout)
{
}

void ActionJobRunner::start(
  const std::string & job_id, const std::string & document, Clock::time_point now)
{
  busy_ = true;
  job_id_ = job_id;
  action_.clear();
  upload_url_.clear();
  Json::Value doc;
  std::string error;
  if (!parse_json(document, doc, error)) {
    fail("bad job document json");
    return;
  }
  if (!doc.isObject() || !doc["ros_action"].isString()) {
    fail("bad job document: expected an object with a \"ros_action\" string");
    return;
  }
  if (doc.isMember("result_s3_presigned_url")) {
    const Json::Value & url = doc["result_s3_presigned_url"];
    error = url.isString() ? check_s3_presigned_url(url.asString()) : "must be a string";
    if (!error.empty()) {
      fail("'result_s3_presigned_url': " + error);
      return;
    }
    upload_url_ = url.asString();
  }
  const std::string action = doc["ros_action"].asString();
  const auto it = allowlist_.find(action);
  if (it == allowlist_.end()) {
    fail("ros_action not allowlisted: " + action);
    return;
  }
  action_ = action;
  RCLCPP_INFO(logger_, "job %s: running %s", job_id_.c_str(), action_.c_str());
  error = effects_.prepare(it->second, doc["goal"]);
  if (!error.empty()) {
    fail(error);
    return;
  }
  preparing_ = true;
  server_deadline_ = now + kServerTimeout;
}

std::optional<ActionJobRunner::Clock::time_point> ActionJobRunner::next_deadline() const
{
  if (cancelling_) {
    return cancel_deadline_;
  }
  if (preparing_) {
    return server_deadline_;
  }
  return std::nullopt;
}

void ActionJobRunner::tick(Clock::time_point now, bool server_ready)
{
  if (cancelling_ && now >= cancel_deadline_) {
    RCLCPP_ERROR(
      logger_, "the action of cancelled job %s did not stop within %" PRId64 " ms; "
      "no longer waiting for it", job_id_.c_str(), static_cast<int64_t>(cancel_timeout_.count()));
    finish();
    return;
  }
  if (!preparing_) {
    return;
  }
  if (server_ready) {
    preparing_ = false;
    effects_.send_goal();
  } else if (now >= server_deadline_) {
    fail("action server unavailable");
  }
}

void ActionJobRunner::goal_response(const std::string & job_id, bool accepted)
{
  if (!is_current(job_id)) {
    return;
  }
  if (!accepted) {
    if (cancelling_) {
      finish();
    } else {
      fail("goal rejected");
    }
    return;
  }
  accepted_ = true;
  if (cancelling_) {
    effects_.cancel_goal();
    return;
  }
  effects_.in_progress(job_id_, {{"state", "accepted"}});
}

void ActionJobRunner::feedback(
  const std::string & job_id, const std::string & json, Clock::time_point now)
{
  if (!is_current(job_id) || cancelling_ || json == last_feedback_) {
    return;
  }
  if (last_feedback_time_ && now - *last_feedback_time_ < feedback_period_) {
    return;
  }
  last_feedback_ = json;
  last_feedback_time_ = now;
  effects_.in_progress(job_id_, {{"feedback", json}});  // a JSON string
}

void ActionJobRunner::result(const std::string & job_id, const Result & result)
{
  if (!is_current(job_id)) {
    return;
  }
  if (cancelling_) {
    RCLCPP_INFO(logger_, "the action of cancelled job %s has stopped", job_id_.c_str());
    finish();
    return;
  }
  if (!upload_url_.empty() && result.error.empty()) {
    RCLCPP_INFO(
      logger_, "job %s (%s): uploading its result (%zu bytes) to S3", job_id_.c_str(),
      action_.c_str(), result.json.size());
    uploading_ = true;
    outcome_ = result.outcome;
    effects_.upload(job_id_, upload_url_, result.json);  // answered by upload_done()
    return;
  }
  // statusDetails values are strings: the result goes in as a JSON string.
  StatusDetails details;
  if (result.error.empty()) {
    details["result"] = result.json;
  } else {
    details["result_error"] = result.error;
  }
  report(result.outcome, std::move(details));
}

void ActionJobRunner::upload_done(
  const std::string & job_id, bool ok, const std::string & error, size_t bytes)
{
  if (!is_current(job_id) || !uploading_) {
    return;
  }
  uploading_ = false;
  if (ok) {
    report(outcome_, {{"result", "{\"uploaded\":true,\"bytes\":" + std::to_string(bytes) + "}"}});
    return;
  }
  StatusDetails details{{"upload_error", error}};
  if (outcome_ == Outcome::Succeeded) {
    // The action did its work, but the caller has no result.
    RCLCPP_WARN(
      logger_, "job %s (%s) FAILED: the upload of its result failed: %s", job_id_.c_str(),
      action_.c_str(), error.c_str());
    details["code"] = "UPLOAD_FAILED";
    effects_.failed(job_id_, details);
    finish();
    return;
  }
  RCLCPP_WARN(
    logger_, "job %s (%s): the upload of its result failed: %s", job_id_.c_str(), action_.c_str(),
    error.c_str());
  report(outcome_, std::move(details));
}

void ActionJobRunner::report(Outcome outcome, StatusDetails details)
{
  if (outcome == Outcome::Succeeded) {
    RCLCPP_INFO(logger_, "job %s (%s) SUCCEEDED", job_id_.c_str(), action_.c_str());
    effects_.succeeded(job_id_, details);
  } else {
    details["code"] = outcome == Outcome::Canceled ? "CANCELED" : "ABORTED";
    RCLCPP_WARN(
      logger_, "job %s (%s) FAILED: the action was %s", job_id_.c_str(), action_.c_str(),
      outcome == Outcome::Canceled ? "canceled on the robot" : "aborted");
    effects_.failed(job_id_, details);
  }
  finish();
}

void ActionJobRunner::ended_in_cloud(const std::string & job_id, Clock::time_point now)
{
  if (!is_current(job_id) || cancelling_) {
    return;
  }
  if (uploading_) {
    RCLCPP_INFO(
      logger_, "job %s ended in the cloud (cancelled, deleted or timed out) while its result "
      "was being uploaded", job_id_.c_str());
    finish();
    return;
  }
  if (preparing_) {
    RCLCPP_INFO(
      logger_, "job %s ended in the cloud (cancelled, deleted or timed out) before its goal was "
      "sent", job_id_.c_str());
    finish();
    return;
  }
  RCLCPP_INFO(
    logger_, "job %s ended in the cloud (cancelled, deleted or timed out); cancelling %s",
    job_id_.c_str(), action_.c_str());
  cancelling_ = true;
  cancel_deadline_ = now + cancel_timeout_;
  if (accepted_) {
    effects_.cancel_goal();
  }
  // Otherwise the goal awaits acceptance: it is cancelled once accepted.
}

void ActionJobRunner::fail(const std::string & error)
{
  RCLCPP_WARN(logger_, "job %s FAILED: %s", job_id_.c_str(), error.c_str());
  effects_.failed(job_id_, {{"error", error}});
  finish();
}

void ActionJobRunner::finish()
{
  busy_ = false;
  preparing_ = false;
  accepted_ = false;
  cancelling_ = false;
  uploading_ = false;
  last_feedback_.clear();
  last_feedback_time_.reset();
  effects_.done();
}

std::map<std::string, ActionJobRunner::Mapping> parse_actions_allowlist(
  const Json::Value & allowlist, std::vector<std::string> & warnings)
{
  std::map<std::string, ActionJobRunner::Mapping> mappings;
  if (!allowlist.isArray()) {
    return mappings;
  }
  // A field that is not a string (e.g. an object, which jsoncpp cannot convert)
  // counts as missing.
  auto field = [](const Json::Value & entry, const char * name) {
      const Json::Value & v = entry[name];
      return v.isString() ? v.asString() : std::string();
    };
  for (const auto & e : allowlist) {
    if (!e.isObject()) {
      warnings.push_back("skipping an allowlist entry that is not an object");
      continue;
    }
    ActionJobRunner::Mapping m;
    m.ros_action = field(e, "ros_action");
    m.ros_type = field(e, "ros_type");
    if (m.ros_action.empty() || m.ros_type.empty()) {
      warnings.push_back(
        "skipping an allowlist entry without \"ros_action\" and \"ros_type\" strings");
      continue;
    }
    const std::string skipped = "ros_action " + m.ros_action + ": skipped; ";
    const std::string unexpected = unexpected_key(e, {"ros_action", "ros_type"});
    if (!unexpected.empty()) {
      warnings.push_back(skipped + "unexpected key \"" + unexpected + "\"");
      continue;
    }
    if (mappings.count(m.ros_action) != 0) {
      warnings.push_back(skipped + "listed twice, the earlier entry applies");
      continue;
    }
    if (m.ros_action[0] != '/') {
      warnings.push_back(
        skipped + "a relative name resolves inside the bridge's namespace; use an absolute name");
      continue;
    }
    mappings[m.ros_action] = m;
  }
  return mappings;
}

}  // namespace common
}  // namespace aws_iot_bridge
