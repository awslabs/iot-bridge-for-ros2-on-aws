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

#include "aws_iot_bridge/common/jobs_client.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <string>
#include <utility>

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
constexpr std::chrono::milliseconds kMaxRetryDelay(60000);
constexpr int kClaimTimeoutFactor = 5;
constexpr const char * kNotFoundCode = "ResourceNotFound";

// The string member \p name of \p doc, or "" if \p doc is not an object or the
// member is not a string (jsoncpp would throw).
std::string string_member(const Json::Value & doc, const char * name)
{
  return doc.isObject() && doc[name].isString() ? doc[name].asString() : "";
}

// The execution in an `execution` object of a notify-next or $next reply.
bool parse_execution(
  const Json::Value & exec, std::string * job_id, std::int64_t * version,
  std::string * document)
{
  if (!exec.isObject()) {
    return false;
  }
  *job_id = string_member(exec, "jobId");
  if (job_id->empty()) {
    return false;
  }
  *version = exec["versionNumber"].isInt64() ? exec["versionNumber"].asInt64() : 0;
  *document = dump_json(exec["jobDocument"]);
  return true;
}
}  // namespace

JobsClient::JobsClient(
  transport::Transport::SharedPtr transport, const std::string & thing_name,
  const rclcpp::Logger & logger, RetryingRequest::WakeAtFn wake_at,
  std::chrono::milliseconds first_retry_delay, RetryingRequest::NowFn now)
: transport_(std::move(transport)), thing_name_(thing_name), logger_(logger),
  wake_at_(wake_at ? std::move(wake_at) : [] (RetryingRequest::Clock::time_point) {}),
  next_request_(
    [this]() {return acked() && !awaiting_final();},
    [this](unsigned attempt) {
      if (attempt > 0) {
        RCLCPP_INFO(logger_, "no reply yet to the request for the next job; requesting it again");
      }
      transport_->publish(next_get_topic_, "{}", Qos::AtLeastOnce);
    },
    wake_at_, first_retry_delay, kMaxRetryDelay, now),
  claim_timeout_(first_retry_delay * kClaimTimeoutFactor),
  rejected_claim_delay_(first_retry_delay), now_(std::move(now))
{
  base_ = "$aws/things/" + thing_name_ + "/jobs";
  notify_next_topic_ = base_ + "/notify-next";
  next_get_topic_ = base_ + "/$next/get";
  next_get_accepted_topic_ = base_ + "/$next/get/accepted";
  next_get_rejected_topic_ = base_ + "/$next/get/rejected";
  update_accepted_filter_ = base_ + "/+/update/accepted";
  update_rejected_filter_ = base_ + "/+/update/rejected";
  next_request_.stop();  // nothing is fetched until a job is wanted
}

JobsClient::~JobsClient()
{
  if (connect_cb_ != 0) {
    transport_->remove_on_connect(connect_cb_);
  }
  if (acked_cb_ != 0) {
    transport_->remove_on_acked(acked_cb_);
  }
  for (const auto id : subscriptions_) {
    transport_->unsubscribe(id);
  }
}

std::string JobsClient::update_topic(const std::string & job_id) const
{
  return base_ + "/" + job_id + "/update";
}

bool JobsClient::acked() const
{
  if (subscriptions_.empty()) {
    return false;
  }
  for (const auto id : subscriptions_) {
    if (!transport_->is_acked(id)) {
      return false;
    }
  }
  return true;
}

void JobsClient::subscribe()
{
  if (!subscriptions_.empty()) {
    return;
  }
  // Registered first, so no SUBACK of ours is missed.
  acked_cb_ = transport_->on_acked([this]() {next_request_.notify_ready();});
  subscriptions_.push_back(
    transport_->subscribe(
      notify_next_topic_, Qos::AtLeastOnce,
      [this](const std::string &, const std::string & payload) {handle_notify_next(payload);}));
  subscriptions_.push_back(
    transport_->subscribe(
      next_get_accepted_topic_, Qos::AtLeastOnce,
      [this](const std::string &, const std::string & payload) {handle_next_accepted(payload);}));
  subscriptions_.push_back(
    transport_->subscribe(
      next_get_rejected_topic_, Qos::AtLeastOnce,
      [this](const std::string &, const std::string & payload) {handle_next_rejected(payload);}));
  subscriptions_.push_back(
    transport_->subscribe(
      update_accepted_filter_, Qos::AtLeastOnce,
      [this](const std::string & topic, const std::string & payload) {
        handle_update_accepted(topic, payload);
      }));
  subscriptions_.push_back(
    transport_->subscribe(
      update_rejected_filter_, Qos::AtLeastOnce,
      [this](const std::string & topic, const std::string & payload) {
        handle_update_rejected(topic, payload);
      }));
}

void JobsClient::start()
{
  subscribe();
  if (connect_cb_ == 0) {
    // Messages sent while offline may have been lost, and a claim in flight with
    // them: fetch again if a job is wanted, or to check that the running job is
    // still pending.
    connect_cb_ = transport_->on_connect([this]() {
          {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!wanted_ && running_job_id_.empty()) {
              return;
            }
            claiming_ = false;
          }
          next_request_.restart();
      });
  }
}

void JobsClient::want_job()
{
  {
    std::lock_guard<std::mutex> lock(mutex_);
    wanted_ = true;
    claiming_ = false;
    running_job_id_.clear();
  }
  next_request_.restart();
}

bool JobsClient::wanted() const
{
  std::lock_guard<std::mutex> lock(mutex_);
  return wanted_;
}

void JobsClient::tick()
{
  bool abandoned = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!final_token_.empty() && now_() >= final_deadline_) {
      final_token_.clear();
      RCLCPP_WARN(
        logger_, "no reply to the final update of job %s; fetching the next job anyway",
        final_job_id_.c_str());
    }
    if (claiming_ && now_() >= claim_deadline_) {
      claiming_ = false;
      abandoned = true;
      RCLCPP_WARN(
        logger_, "no reply to the claim of job %s; requesting the next job again",
        claim_.job_id.c_str());
    }
  }
  if (abandoned) {
    next_request_.restart();
  }
  next_request_.tick();

  // Each wake-up is for the earliest deadline; ask again for those still ahead.
  std::vector<RetryingRequest::Clock::time_point> deadlines;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!final_token_.empty()) {
      deadlines.push_back(final_deadline_);
    }
    if (claiming_) {
      deadlines.push_back(claim_deadline_);
    }
  }
  for (const auto deadline : deadlines) {
    wake_at_(deadline);
  }
}

void JobsClient::handle_notify_next(const std::string & payload)
{
  Json::Value doc;
  std::string err;
  if (!parse_json(payload, doc, err)) {
    return;
  }
  Execution execution;
  const bool has_execution =
    parse_execution(doc["execution"], &execution.job_id, &execution.version, &execution.document);
  check_running(has_execution ? execution.job_id : "");
  if (has_execution) {
    offer(execution);
  }
}

void JobsClient::check_running(const std::string & next_job_id)
{
  std::string ended;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (running_job_id_.empty() || running_job_id_ == next_job_id) {
      return;
    }
    ended = running_job_id_;
    running_job_id_.clear();
  }
  // The actions bridge logs what it does about it.
  RCLCPP_DEBUG(
    logger_, "job %s is no longer pending in AWS (cancelled, deleted or timed out)",
    ended.c_str());
  if (on_cancelled_) {
    on_cancelled_(ended);
  }
}

void JobsClient::handle_next_accepted(const std::string & payload)
{
  Json::Value doc;
  std::string err;
  if (!parse_json(payload, doc, err)) {
    RCLCPP_WARN(logger_, "unreadable reply to the request for the next job: %s", err.c_str());
    return;
  }
  Execution execution;
  if (parse_execution(
      doc["execution"], &execution.job_id, &execution.version, &execution.document))
  {
    check_running(execution.job_id);
    if (!wanted()) {
      next_request_.stop();  // only checking the running job
    }
    offer(execution);
  } else {
    check_running("");
    next_request_.stop();  // nothing is pending; notify-next announces the next one
  }
}

void JobsClient::handle_next_rejected(const std::string & payload)
{
  Json::Value doc;
  std::string err;
  if (parse_json(payload, doc, err) && string_member(doc, "code") == kNotFoundCode) {
    check_running("");
    next_request_.stop();  // nothing is pending
    return;
  }
  RCLCPP_WARN(logger_, "request for the next job rejected: %s", payload.c_str());
}

void JobsClient::offer(const Execution & execution)
{
  Json::Value claim(Json::objectValue);
  claim["status"] = "IN_PROGRESS";
  claim["expectedVersion"] = static_cast<Json::Int64>(execution.version);
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!wanted_ || claiming_ || !final_token_.empty()) {
      return;  // the fetch made once the final update is applied finds it
    }
    claiming_ = true;
    claim_ = execution;
    claim_token_ = "claim-" + execution.job_id + "-" + std::to_string(++claim_count_);
    claim_deadline_ = now_() + claim_timeout_;
    claim["clientToken"] = claim_token_;
  }
  // Asked for first: a claim that cannot be sent (publish throws) is abandoned too.
  wake_at_(now_() + claim_timeout_);  // to abandon the claim if no reply comes
  transport_->publish(update_topic(execution.job_id), dump_json(claim), Qos::AtLeastOnce);
}

bool JobsClient::is_claim_reply(const std::string & payload)
{
  Json::Value doc;
  std::string err;
  if (!parse_json(payload, doc, err)) {
    return false;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  return claiming_ && string_member(doc, "clientToken") == claim_token_;
}

void JobsClient::handle_update_accepted(const std::string &, const std::string & payload)
{
  if (is_final_reply(payload)) {
    next_request_.notify_ready();  // the fetch, held until now, can go ahead
    return;
  }
  if (!is_claim_reply(payload)) {
    return;
  }
  Execution claimed;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    claimed = claim_;
    claiming_ = false;
    wanted_ = false;
    running_job_id_ = claimed.job_id;
  }
  next_request_.stop();
  if (on_job_) {
    on_job_(claimed.job_id, claimed.document);
  }
}

void JobsClient::handle_update_rejected(const std::string & topic, const std::string & payload)
{
  if (is_claim_reply(payload)) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      claiming_ = false;
      RCLCPP_INFO(
        logger_, "claim of job %s rejected (%s); requesting the next job again",
        claim_.job_id.c_str(), payload.c_str());
    }
    next_request_.restart(rejected_claim_delay_);
    return;
  }
  if (is_final_reply(payload)) {  // a rejected final update is an answer too
    next_request_.notify_ready();
  }
  // An execution that AWS itself has ended (cancelled, removed or timed out, or
  // deleted) rejects further updates, e.g. one sent just before the notify-next
  // that ends the job arrived: expected, not an error.
  Json::Value doc;
  std::string err;
  if (parse_json(payload, doc, err)) {
    const std::string code = string_member(doc, "code");
    const std::string status =
      doc.isObject() ? string_member(doc["executionState"], "status") : "";
    if (code == kNotFoundCode || status == "CANCELED" || status == "REMOVED" ||
      status == "TIMED_OUT")
    {
      RCLCPP_INFO(
        logger_, "update not applied (%s): the execution was %s in AWS", topic.c_str(),
        code == kNotFoundCode ? "deleted" : status.c_str());
      return;
    }
  }
  RCLCPP_WARN(
    logger_, "job execution update rejected (%s): %s", topic.c_str(), payload.c_str());
}

std::string JobsClient::status_detail_value(const std::string & value)
{
  std::string out = value;
  for (char & c : out) {
    const auto byte = static_cast<unsigned char>(c);
    if (byte < 0x20 || byte == 0x7f) {
      c = ' ';  // AWS rejects control characters in a value
    }
  }
  if (out.size() > kMaxStatusDetailBytes) {
    // Bytes >= characters, so cutting by bytes always fits. Back up to a UTF-8
    // character boundary (continuation bytes are 10xxxxxx) to keep it valid.
    const std::string marker = kTruncatedMarker;
    size_t cut = kMaxStatusDetailBytes - marker.size();
    while (cut > 0 && (static_cast<unsigned char>(out[cut]) & 0xC0) == 0x80) {
      --cut;
    }
    out = out.substr(0, cut) + marker;
  }
  return out;
}

void JobsClient::publish_update(
  const std::string & job_id, const std::string & status, const StatusDetails & details)
{
  Json::Value doc(Json::objectValue);
  doc["status"] = status;
  Json::Value status_details(Json::objectValue);
  for (const auto & [key, value] : details) {
    const std::string valid = status_detail_value(value);
    if (!valid.empty()) {  // AWS rejects empty values
      status_details[key] = valid;
    }
  }
  if (!status_details.empty()) {
    doc["statusDetails"] = status_details;
  }
  const bool final = status == "SUCCEEDED" || status == "FAILED";
  if (final) {
    // Until AWS has applied this, the job may still look IN_PROGRESS to a fetch.
    std::lock_guard<std::mutex> lock(mutex_);
    final_token_ = "final-" + job_id + "-" + std::to_string(++claim_count_);
    final_job_id_ = job_id;
    final_deadline_ = now_() + claim_timeout_;
    doc["clientToken"] = final_token_;
  }
  // Asked for first: an update that cannot be sent (publish throws) is never
  // answered, and the fetch is released at the timeout.
  if (final) {
    wake_at_(now_() + claim_timeout_);  // to stop waiting if no reply comes
  }
  transport_->publish(update_topic(job_id), dump_json(doc), Qos::AtLeastOnce);
}

bool JobsClient::awaiting_final() const
{
  std::lock_guard<std::mutex> lock(mutex_);
  return !final_token_.empty();
}

bool JobsClient::is_final_reply(const std::string & payload)
{
  Json::Value doc;
  std::string err;
  if (!parse_json(payload, doc, err)) {
    return false;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  if (final_token_.empty() || string_member(doc, "clientToken") != final_token_) {
    return false;
  }
  final_token_.clear();
  return true;
}

void JobsClient::update_in_progress(const std::string & job_id, const StatusDetails & details)
{
  publish_update(job_id, "IN_PROGRESS", details);
}

void JobsClient::update_succeeded(const std::string & job_id, const StatusDetails & details)
{
  publish_update(job_id, "SUCCEEDED", details);
}

void JobsClient::update_failed(const std::string & job_id, const StatusDetails & details)
{
  publish_update(job_id, "FAILED", details);
}

}  // namespace common
}  // namespace aws_iot_bridge
