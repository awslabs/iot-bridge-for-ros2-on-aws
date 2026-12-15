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

#ifndef AWS_IOT_BRIDGE__COMMON__JOBS_CLIENT_HPP_
#define AWS_IOT_BRIDGE__COMMON__JOBS_CLIENT_HPP_

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "aws_iot_bridge/common/retrying_request.hpp"
#include "aws_iot_bridge/transport/transport.hpp"
#include "rclcpp/logger.hpp"

namespace aws_iot_bridge
{
namespace common
{

/// Minimal AWS IoT Jobs device client over the abstract Transport, following the
/// documented online device workflow. For thing `T`:
///   notify-next (recv):            $aws/things/T/jobs/notify-next
///   describe next (pub):           $aws/things/T/jobs/$next/get
///     accepted / rejected (recv):  $aws/things/T/jobs/$next/get/{accepted,rejected}
///   update (pub):                  $aws/things/T/jobs/<jobId>/update
///     accepted / rejected (recv):  $aws/things/T/jobs/+/update/{accepted,rejected}
///
/// The owner calls want_job() whenever it can take a job: the client then fetches
/// the next pending execution (read-only) and claims it with an UpdateJobExecution
/// to IN_PROGRESS that carries the execution's expectedVersion, so a stale view
/// (the execution changed or was finished meanwhile) is rejected instead of
/// run twice. The job is handed to on_job() only after AWS accepts the claim.
///
/// The fetch is sent once the reply subscriptions are acknowledged, repeated with
/// back-off until AWS answers (an execution, or nothing pending), and sent again
/// after every reconnect. notify-next carries the next execution too, so while a
/// job is wanted it is another candidate to claim. A claim whose reply never
/// arrives is abandoned after a timeout and fetched again. After a final update
/// (SUCCEEDED/FAILED) nothing is fetched or claimed until AWS has answered it (or
/// the same timeout), since until then the finished job still looks IN_PROGRESS.
///
/// A claimed job is "running" until the owner calls want_job() again. AWS never
/// tells a device that its job was cancelled, deleted or timed out; it only
/// changes which execution is next. While a job runs it is the next execution
/// (an IN_PROGRESS execution comes before QUEUED ones), so a notify-next naming
/// another job, or none, means it has ended in the cloud, and on_cancelled() is
/// called. A notification sent while offline is lost, so after every reconnect
/// while a job runs the next execution is fetched, and the reply is judged the
/// same way. Updates rejected because AWS has ended the execution are expected
/// and logged at INFO; other rejections of execution updates are logged at WARN.
///
/// Handlers run on the TRANSPORT thread (hand work to the executor). The
/// destructor unsubscribes.
///
/// statusDetails is a string -> string map (UpdateJobExecution): values must be
/// 1..1024 characters with no control characters. Updates enforce that, so a
/// value can never get the update rejected: empty values are dropped, control
/// characters become spaces, longer values are cut to fit and end with
/// kTruncatedMarker.
///
/// CANCELED is cloud-initiated; the device never publishes it.
class JobsClient
{
public:
  /// (jobId, jobDocumentJson) for a started execution.
  using JobHandler =
    std::function<void(const std::string & job_id, const std::string & job_document)>;
  /// jobId of a running job that AWS no longer has pending.
  using CancelHandler = std::function<void(const std::string & job_id)>;
  /// statusDetails: key -> value (keys are the caller's own constants).
  using StatusDetails = std::map<std::string, std::string>;

  static constexpr size_t kMaxStatusDetailBytes = 1024;  // AWS limit is 1024 characters
  static constexpr const char * kTruncatedMarker = "...[truncated]";

  /// `value` made valid for statusDetails (see class comment); "" means drop it.
  static std::string status_detail_value(const std::string & value);

  /// \p wake_at is how the client asks its owner for a tick() (see
  /// RetryingRequest). \p first_retry_delay is the wait before the first repeat
  /// of an unanswered fetch; it doubles each time up to a minute. A claim is
  /// abandoned after five times that. Time comes from \p now (tests pass a
  /// fake clock).
  JobsClient(
    transport::Transport::SharedPtr transport,
    const std::string & thing_name,
    const rclcpp::Logger & logger = rclcpp::get_logger("aws_iot_bridge.jobs"),
    RetryingRequest::WakeAtFn wake_at = {},
    std::chrono::milliseconds first_retry_delay = std::chrono::seconds(2),
    RetryingRequest::NowFn now = RetryingRequest::Clock::now);
  ~JobsClient();

  JobsClient(const JobsClient &) = delete;
  JobsClient & operator=(const JobsClient &) = delete;

  /// Called, once per want_job(), with an execution this client has claimed.
  void on_job(JobHandler cb) {on_job_ = std::move(cb);}
  /// Called, at most once per running job, when AWS no longer has it pending
  /// (cancelled, deleted or timed out). Its execution can no longer be updated.
  void on_cancelled(CancelHandler cb) {on_cancelled_ = std::move(cb);}

  /// Subscribe to notify-next, the $next reply topics and the update replies.
  /// Idempotent.
  void subscribe();

  /// subscribe(), then serve want_job(). The owner calls tick() when asked
  /// through wake_at: it sends the fetch and its retries, and gives up on
  /// unanswered claims and final updates.
  void start();
  void tick();

  /// The owner can take a job now: fetch the next pending execution and claim it.
  /// Call it at startup and each time a job is finished (which ends the running
  /// job, if any). Thread-safe.
  void want_job();

  /// True while a job is wanted and none has been claimed yet.
  bool wanted() const;

  void update_in_progress(const std::string & job_id, const StatusDetails & details = {});
  void update_succeeded(const std::string & job_id, const StatusDetails & details = {});
  void update_failed(const std::string & job_id, const StatusDetails & details = {});

private:
  std::string update_topic(const std::string & job_id) const;

  struct Execution
  {
    std::string job_id;
    std::int64_t version = 0;
    std::string document;  ///< the job document, as JSON
  };

  void publish_update(
    const std::string & job_id, const std::string & status, const StatusDetails & details);
  void handle_next_accepted(const std::string & payload);
  void handle_next_rejected(const std::string & payload);
  void handle_notify_next(const std::string & payload);
  void handle_update_accepted(const std::string & topic, const std::string & payload);
  void handle_update_rejected(const std::string & topic, const std::string & payload);
  void offer(const Execution & execution);
  // The next execution is now known (from notify-next or a fetch): \p next_job_id
  // ("" if none). If a job is running and that is not it, the job has ended.
  void check_running(const std::string & next_job_id);
  bool is_claim_reply(const std::string & payload);
  // True if \p payload answers the outstanding final update, which it then clears.
  bool is_final_reply(const std::string & payload);
  bool awaiting_final() const;
  bool acked() const;

  transport::Transport::SharedPtr transport_;
  std::string thing_name_;
  rclcpp::Logger logger_;
  std::string base_;  // $aws/things/T/jobs
  std::string notify_next_topic_;
  std::string next_get_topic_;
  std::string next_get_accepted_topic_;
  std::string next_get_rejected_topic_;
  std::string update_accepted_filter_;
  std::string update_rejected_filter_;

  JobHandler on_job_;
  CancelHandler on_cancelled_;
  std::vector<transport::SubscriptionId> subscriptions_;

  RetryingRequest::WakeAtFn wake_at_;
  RetryingRequest next_request_;  // after wake_at_, which it is given
  transport::SubscriptionId connect_cb_ = 0;
  transport::SubscriptionId acked_cb_ = 0;
  std::chrono::milliseconds claim_timeout_;
  std::chrono::milliseconds rejected_claim_delay_;
  RetryingRequest::NowFn now_;

  mutable std::mutex mutex_;  // guards the claim state below
  bool wanted_ = false;
  bool claiming_ = false;
  std::string running_job_id_;  ///< claimed and not yet finished; "" if none
  Execution claim_;
  std::string claim_token_;  ///< clientToken that tells the claim's reply from other replies
  std::string final_token_;  ///< clientToken of an unanswered final update; "" if none
  std::string final_job_id_;
  std::chrono::steady_clock::time_point final_deadline_{};
  std::uint64_t claim_count_ = 0;
  std::chrono::steady_clock::time_point claim_deadline_{};
};

}  // namespace common
}  // namespace aws_iot_bridge

#endif  // AWS_IOT_BRIDGE__COMMON__JOBS_CLIENT_HPP_
