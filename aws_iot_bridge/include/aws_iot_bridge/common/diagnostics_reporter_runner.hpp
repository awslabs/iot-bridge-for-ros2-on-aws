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

#ifndef AWS_IOT_BRIDGE__COMMON__DIAGNOSTICS_REPORTER_RUNNER_HPP_
#define AWS_IOT_BRIDGE__COMMON__DIAGNOSTICS_REPORTER_RUNNER_HPP_

#include <chrono>
#include <cstddef>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>

#include "diagnostic_msgs/msg/diagnostic_array.hpp"
#include "diagnostic_msgs/msg/diagnostic_status.hpp"
#include "json/json.h"
#include "rclcpp/logger.hpp"

namespace aws_iot_bridge
{
namespace common
{

/// Turns the ROS 2 `/diagnostics` stream into the `aws_iot_bridge_diagnostics` shadow's
/// reported state: decides when something changed, when to report it and what
/// the report says. It does not touch ROS or the transport itself: the node
/// feeds it events, and it acts through Effects. Times are passed in, never read.
///
/// It keeps the latest DiagnosticStatus of every component. A change is any
/// difference between the state the report would now have and the state last
/// reported: a component appearing, or any of its fields (level, message,
/// hardware_id, values) changing. Reports are rate limited, not debounced: a
/// change is reported at once if enough time has passed since the last report,
/// else when it has. Enough is kLevelInterval if a component appeared or its
/// level, message or hardware_id changed (a component going silent is marked
/// STALE by the aggregator, which is a level change), else the longer
/// kDetailInterval (only values changed: measurements, which may change at
/// every message). A level change that comes while a detail change waits
/// shortens the wait. The report sent is the state at that time, so a change
/// that is undone meanwhile is not reported. The first report after the bridge
/// starts waits one kLevelInterval, to collect the components of the first
/// messages (each publishing node sends only its own). A status with a level
/// other than OK / WARN / ERROR / STALE is ignored, with a warning.
///
/// The report holds `overall` (the worst level: ERROR > WARN > STALE > OK), a
/// `summary` count by level and the `components` (level, message, hardware_id
/// and `values`). The shadow service merges a reported update into what it
/// holds: a field left out keeps its old value. So a `values` entry no longer
/// true is reported as `null` (which deletes it), and the first report after
/// the bridge starts first deletes the whole `components` object, which may
/// hold fields from an earlier run. That delete is its own update, and AWS may
/// apply two updates in either order, so the report waits until AWS has
/// accepted the delete (accepted() with the delete's client token); a delete not
/// accepted within kRetryDelay is sent again, with a new token.
///
/// A report that cannot be submitted (the effect throws) is kept and retried
/// after a delay (kRetryDelay), which does not restart the interval. Nothing
/// polls: the owner ticks the runner at next_deadline().
class DiagnosticsReporterRunner
{
public:
  using Clock = std::chrono::steady_clock;

  /// Hardcoded: the output is monitoring state, not real-time control, so
  /// there is nothing to tune.
  static constexpr std::chrono::seconds kLevelInterval{10};
  static constexpr std::chrono::seconds kDetailInterval{300};
  static constexpr std::chrono::seconds kRetryDelay{1};

  struct Effects
  {
    /// Report \p reported_json (a JSON object) as the shadow's reported state,
    /// with \p client_token if it is not empty (AWS echoes it when it accepts
    /// the update). May throw if it cannot be submitted.
    std::function<void(const std::string & reported_json, const std::string & client_token)>
    report;
  };

  /// The intervals are the constants above except in tests.
  DiagnosticsReporterRunner(
    Effects effects, rclcpp::Logger logger,
    std::chrono::milliseconds level_interval = kLevelInterval,
    std::chrono::milliseconds detail_interval = kDetailInterval,
    std::chrono::milliseconds retry_delay = kRetryDelay);

  // ---- Events ----
  /// A /diagnostics message arrived.
  void ingest(const diagnostic_msgs::msg::DiagnosticArray & msg, Clock::time_point now);
  /// AWS accepted the shadow update that carried \p client_token.
  void accepted(const std::string & client_token);
  /// Reports if a change is due (see the class comment) or a failed report is
  /// due for a retry.
  void tick(Clock::time_point now);
  /// When tick() next has something to do, if anything.
  std::optional<Clock::time_point> next_deadline() const;

private:
  enum class Pending { None, Detail, Level };

  // Value keys last reported per component.
  using ReportedValues = std::map<std::string, std::set<std::string>>;

  // Builds the report of the current components into \p report; \p
  // reported_values gets the value keys it holds. With \p deletions the report
  // also nulls what was reported before and is no longer true.
  void build(bool deletions, ReportedValues & reported_values, Json::Value & report) const;
  // The state the report would now have, without the deletions: what the
  // shadow holds once it is reported.
  Json::Value build_state() const;
  // The report to send.
  std::string build_report(ReportedValues & reported_values) const;
  // What kind of change the current components are from what was reported.
  Pending pending_change() const;

  Effects effects_;
  rclcpp::Logger logger_;
  std::map<std::string, diagnostic_msgs::msg::DiagnosticStatus> components_;
  std::set<std::string> warned_;  // components whose bad level was reported
  std::chrono::milliseconds level_interval_;
  std::chrono::milliseconds detail_interval_;
  std::chrono::milliseconds retry_delay_;
  Pending pending_ = Pending::None;
  Clock::time_point pending_since_{};  // the first change, before anything was reported
  std::optional<Clock::time_point> last_reported_at_;
  Clock::time_point retry_at_{};  // after a failed report
  bool cleared_ = false;          // AWS accepted the delete of the components at the start
  std::optional<Clock::time_point> clear_sent_at_;  // the delete, awaiting acceptance
  std::string clear_token_;       // its client token
  unsigned clears_sent_ = 0;
  Json::Value reported_state_;    // as last reported
  // As last reported.
  std::map<std::string, diagnostic_msgs::msg::DiagnosticStatus> reported_components_;
  ReportedValues reported_values_;
  std::string last_error_;
};

}  // namespace common
}  // namespace aws_iot_bridge

#endif  // AWS_IOT_BRIDGE__COMMON__DIAGNOSTICS_REPORTER_RUNNER_HPP_
