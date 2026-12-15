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

#ifndef AWS_IOT_BRIDGE__COMMON__ACTION_JOB_RUNNER_HPP_
#define AWS_IOT_BRIDGE__COMMON__ACTION_JOB_RUNNER_HPP_

#include <chrono>
#include <cstddef>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "json/json.h"
#include "rclcpp/logger.hpp"

namespace aws_iot_bridge
{
namespace common
{

/// Runs one AWS IoT Job at a time as a ROS action goal: decides what to send
/// to the action and which Job updates to report, for each thing that happens
/// to the job and its goal. It does not touch ROS or AWS itself: the node feeds
/// it events, and it acts through Effects. Times are passed in, never read.
///
/// A job: the document names an allowlisted `ros_action`; its `goal` is prepared
/// (Effects::prepare), sent once the action server is ready (within 5 s), then
/// reported IN_PROGRESS when accepted, with feedback (on change, at most once
/// per feedback period), and SUCCEEDED or FAILED with the result.
///
/// A document may also carry `result_s3_presigned_url` (a presigned S3 PUT URL,
/// see check_s3_presigned_url(); e.g. from the Jobs upload placeholder). Then the
/// result is uploaded there (Effects::upload) instead of put in the status
/// details, which say `result` = `{"uploaded":true,"bytes":N}`; a failed upload
/// fails the job (`code` UPLOAD_FAILED if the action succeeded, `upload_error`).
///
/// A job that ends in the cloud (cancelled, deleted or timed out by AWS) stops
/// its action: a goal not yet sent is dropped, a goal awaiting acceptance is
/// cancelled once accepted, and a running goal is cancelled. Nothing more is
/// reported for it, and the job is done when the action ends, or after the
/// cancel timeout if it does not (or at once, if its result is being uploaded).
///
/// Events naming a job other than the current one (late callbacks of a job
/// already given up on) are ignored.
class ActionJobRunner
{
public:
  /// An allowlist entry: a ROS action a Job may drive.
  struct Mapping
  {
    std::string ros_action;   ///< ROS action name; a Job document's `ros_action` must match it
    std::string ros_type;     ///< e.g. "example_interfaces/action/Fibonacci"
  };

  using StatusDetails = std::map<std::string, std::string>;

  /// How the runner acts on the world (the node supplies these).
  struct Effects
  {
    /// Build the goal for \p mapping from \p goal and create the action
    /// client. \returns "" on success, else why it could not.
    std::function<std::string(const Mapping & mapping, const Json::Value & goal)> prepare;
    std::function<void()> send_goal;    ///< send the prepared goal
    std::function<void()> cancel_goal;  ///< cancel the accepted goal
    std::function<void(const std::string & job_id, const StatusDetails & details)> in_progress;
    std::function<void(const std::string & job_id, const StatusDetails & details)> succeeded;
    std::function<void(const std::string & job_id, const StatusDetails & details)> failed;
    /// PUT \p body (the result as JSON) to \p url; answered by upload_done().
    std::function<void(const std::string & job_id, const std::string & url,
      const std::string & body)> upload;
    /// The job is over: release its client and goal, and fetch the next job.
    std::function<void()> done;
  };

  /// How a goal ended.
  enum class Outcome {Succeeded, Canceled, Aborted};

  /// A goal's result: the result message as JSON, or why it could not be read.
  struct Result
  {
    Outcome outcome = Outcome::Aborted;
    std::string json;
    std::string error;
  };

  static constexpr std::chrono::seconds kServerTimeout{5};

  /// \p allowlist is the actions a job may drive, by `ros_action` (see
  /// parse_actions_allowlist()).
  /// Feedback is reported at most once per \p feedback_period; a goal asked to
  /// cancel has \p cancel_timeout to stop.
  ActionJobRunner(
    Effects effects, std::map<std::string, Mapping> allowlist, rclcpp::Logger logger,
    std::chrono::milliseconds feedback_period = std::chrono::milliseconds(1000),
    std::chrono::milliseconds cancel_timeout = std::chrono::milliseconds(30000));

  const std::map<std::string, Mapping> & allowlist() const {return allowlist_;}

  using Clock = std::chrono::steady_clock;

  // ---- Events ----
  /// A job was claimed for this thing.
  void start(const std::string & job_id, const std::string & document, Clock::time_point now);
  /// Something may have changed (a deadline, or the action server appearing),
  /// with whether the current goal's action server is ready.
  void tick(Clock::time_point now, bool server_ready);
  /// When tick() must next be called for a deadline (the owner ticks it then,
  /// and on ROS graph changes), if any.
  std::optional<Clock::time_point> next_deadline() const;
  void goal_response(const std::string & job_id, bool accepted);
  void feedback(const std::string & job_id, const std::string & json, Clock::time_point now);
  void result(const std::string & job_id, const Result & result);
  /// The upload of the result ended: \p ok, else \p error; \p bytes uploaded.
  void upload_done(
    const std::string & job_id, bool ok, const std::string & error, size_t bytes);
  /// The job's execution ended in the cloud (it can no longer be updated).
  void ended_in_cloud(const std::string & job_id, Clock::time_point now);

private:
  bool is_current(const std::string & job_id) const {return busy_ && job_id == job_id_;}
  void fail(const std::string & error);
  // Report the goal's \p outcome with \p details, then finish.
  void report(Outcome outcome, StatusDetails details);
  void finish();

  Effects effects_;
  rclcpp::Logger logger_;
  std::map<std::string, Mapping> allowlist_;
  std::chrono::milliseconds feedback_period_;
  std::chrono::milliseconds cancel_timeout_;

  bool busy_ = false;
  std::string job_id_;
  std::string action_;  ///< the job's ros_action, once known
  std::string upload_url_;  ///< the job's result_s3_presigned_url, if any
  bool uploading_ = false;      // the result is being uploaded
  Outcome outcome_ = Outcome::Aborted;  // the goal's outcome, while uploading
  bool preparing_ = false;      // prepared, waiting for the action server
  Clock::time_point server_deadline_{};
  bool accepted_ = false;       // the goal was accepted
  bool cancelling_ = false;     // the job ended in the cloud; its action is stopping
  Clock::time_point cancel_deadline_{};
  std::string last_feedback_;
  std::optional<Clock::time_point> last_feedback_time_;
};

/// The actions in an `allowlist` array (`[{ ros_action, ros_type }]`), by
/// `ros_action`; a non-array gives none. An entry is skipped, with a
/// warning in \p warnings, if it is not an object, lacks one of those fields as
/// a string, has another key, repeats an earlier entry's `ros_action`, or has a
/// relative `ros_action` (it would resolve inside the bridge's namespace).
std::map<std::string, ActionJobRunner::Mapping> parse_actions_allowlist(
  const Json::Value & allowlist, std::vector<std::string> & warnings);

}  // namespace common
}  // namespace aws_iot_bridge

#endif  // AWS_IOT_BRIDGE__COMMON__ACTION_JOB_RUNNER_HPP_
