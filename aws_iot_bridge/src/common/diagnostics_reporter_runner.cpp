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

#include "aws_iot_bridge/common/diagnostics_reporter_runner.hpp"

#include <algorithm>
#include <exception>
#include <string>
#include <utility>

#include "aws_iot_bridge/common/json_util.hpp"
#include "json/json.h"
#include "rclcpp/logging.hpp"

namespace aws_iot_bridge
{
namespace common
{

using diagnostic_msgs::msg::DiagnosticStatus;

namespace
{
constexpr const char * kDeleteComponents = R"({"components":null})";

bool known_level(uint8_t level)
{
  return level == DiagnosticStatus::OK || level == DiagnosticStatus::WARN ||
         level == DiagnosticStatus::ERROR || level == DiagnosticStatus::STALE;
}

const char * label(uint8_t level)
{
  switch (level) {
    case DiagnosticStatus::WARN: return "WARN";
    case DiagnosticStatus::ERROR: return "ERROR";
    case DiagnosticStatus::STALE: return "STALE";
    default: return "OK";
  }
}

// Rank for the "worst wins" rollup: ERROR > WARN > STALE > OK.
int severity(uint8_t level)
{
  switch (level) {
    case DiagnosticStatus::ERROR: return 3;
    case DiagnosticStatus::WARN: return 2;
    case DiagnosticStatus::STALE: return 1;
    default: return 0;
  }
}
}  // namespace

DiagnosticsReporterRunner::DiagnosticsReporterRunner(
  Effects effects, rclcpp::Logger logger, std::chrono::milliseconds level_interval,
  std::chrono::milliseconds detail_interval, std::chrono::milliseconds retry_delay)
: effects_(std::move(effects)), logger_(std::move(logger)), level_interval_(level_interval),
  detail_interval_(detail_interval), retry_delay_(retry_delay)
{
}

void DiagnosticsReporterRunner::ingest(
  const diagnostic_msgs::msg::DiagnosticArray & msg, Clock::time_point now)
{
  for (const auto & status : msg.status) {
    if (!known_level(status.level)) {
      if (warned_.insert(status.name).second) {
        RCLCPP_WARN(
          logger_, "ignoring diagnostics from '%s': unknown level %u", status.name.c_str(),
          static_cast<unsigned>(status.level));
      }
      continue;
    }
    components_[status.name] = status;
  }
  const bool was_pending = pending_ != Pending::None;
  pending_ = pending_change();
  if (pending_ != Pending::None && !was_pending) {
    pending_since_ = now;
  }
}

DiagnosticsReporterRunner::Pending DiagnosticsReporterRunner::pending_change() const
{
  if (components_.empty()) {
    return Pending::None;  // nothing to report, and nothing was reported before
  }
  if (components_.size() != reported_components_.size()) {
    return Pending::Level;
  }
  // A level, message or hardware ID change is a state change (OK -> WARN,
  // "active" -> "inactive"); values are measurements, which may change at
  // every message.
  for (const auto & [name, status] : components_) {
    const auto reported = reported_components_.find(name);
    if (reported == reported_components_.end() || reported->second.level != status.level ||
      reported->second.message != status.message ||
      reported->second.hardware_id != status.hardware_id)
    {
      return Pending::Level;
    }
  }
  return build_state() == reported_state_ ? Pending::None : Pending::Detail;
}

void DiagnosticsReporterRunner::tick(Clock::time_point now)
{
  pending_ = pending_change();  // a change may have been undone meanwhile
  const auto due = next_deadline();
  if (!due || now < *due) {
    return;
  }
  try {
    if (!cleared_) {
      // The report waits until AWS accepts the delete (see accepted()); a
      // delete not accepted by the next deadline is sent again.
      clear_token_ = "diagnostics-clear-" + std::to_string(++clears_sent_);
      effects_.report(kDeleteComponents, clear_token_);
      clear_sent_at_ = now;
      return;
    }
    ReportedValues reported_values;
    effects_.report(build_report(reported_values), "");
    reported_state_ = build_state();
    reported_components_ = components_;
    reported_values_ = std::move(reported_values);
    last_reported_at_ = now;
    pending_ = Pending::None;
    last_error_.clear();
  } catch (const std::exception & e) {
    retry_at_ = now + retry_delay_;
    if (last_error_ != e.what()) {
      RCLCPP_WARN(logger_, "cannot report diagnostics, will retry: %s", e.what());
      last_error_ = e.what();
    }
  }
}

void DiagnosticsReporterRunner::accepted(const std::string & client_token)
{
  if (!cleared_ && clear_sent_at_ && client_token == clear_token_) {
    cleared_ = true;
    clear_sent_at_.reset();
    reported_values_.clear();
  }
}

std::optional<DiagnosticsReporterRunner::Clock::time_point>
DiagnosticsReporterRunner::next_deadline() const
{
  if (pending_ == Pending::None) {
    return std::nullopt;
  }
  // Nothing was reported yet: wait one window for the first messages to come in.
  const auto due = last_reported_at_ ?
    *last_reported_at_ + (pending_ == Pending::Level ? level_interval_ : detail_interval_) :
    pending_since_ + level_interval_;
  const auto ready = std::max(due, retry_at_);
  if (!cleared_ && clear_sent_at_) {
    return std::max(ready, *clear_sent_at_ + retry_delay_);  // the delete, sent again
  }
  return ready;
}

Json::Value DiagnosticsReporterRunner::build_state() const
{
  ReportedValues ignored;
  Json::Value state;
  build(/*deletions=*/false, ignored, state);
  return state;
}

std::string DiagnosticsReporterRunner::build_report(ReportedValues & reported_values) const
{
  Json::Value report;
  build(/*deletions=*/true, reported_values, report);
  return dump_json(report);
}

void DiagnosticsReporterRunner::build(
  bool deletions, ReportedValues & reported_values, Json::Value & report) const
{
  Json::Value components(Json::objectValue);
  int counts[4] = {0, 0, 0, 0};  // OK, WARN, ERROR, STALE
  int worst = 0;
  for (const auto & [name, status] : components_) {
    counts[status.level]++;
    worst = std::max(worst, severity(status.level));

    Json::Value component(Json::objectValue);
    component["level"] = label(status.level);
    component["message"] = status.message;
    component["hardware_id"] = status.hardware_id;

    std::set<std::string> keys;
    Json::Value values(Json::objectValue);
    for (const auto & kv : status.values) {
      values[kv.key] = kv.value;
      keys.insert(kv.key);
    }
    // What was reported before and is no longer true is deleted with null.
    const auto before = reported_values_.find(name);
    if (deletions && before != reported_values_.end()) {
      for (const auto & key : before->second) {
        if (keys.count(key) == 0) {
          values[key] = Json::Value();
        }
      }
    }
    if (!keys.empty()) {
      component["values"] = values;
      reported_values[name] = keys;
    } else if (deletions && before != reported_values_.end()) {
      component["values"] = Json::Value();  // all of them are gone
    }
    components[name] = component;
  }

  const char * levels[4] = {"OK", "WARN", "ERROR", "STALE"};
  Json::Value summary(Json::objectValue);
  for (int i = 0; i < 4; ++i) {
    summary[levels[i]] = counts[i];
  }
  const char * overall[4] = {"OK", "STALE", "WARN", "ERROR"};

  report = Json::Value(Json::objectValue);
  report["overall"] = overall[worst];
  report["summary"] = summary;
  report["components"] = components;
}

}  // namespace common
}  // namespace aws_iot_bridge
