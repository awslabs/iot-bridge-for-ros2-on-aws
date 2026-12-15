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

#ifndef AWS_IOT_BRIDGE__COMMON__SERVICE_COMMAND_RUNNER_HPP_
#define AWS_IOT_BRIDGE__COMMON__SERVICE_COMMAND_RUNNER_HPP_

#include <chrono>
#include <cstddef>
#include <functional>
#include <list>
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

/// Runs AWS IoT Command executions as ROS service calls: decides which service
/// each execution calls with what request, when it is sent, and how it is
/// answered. It does not touch ROS or AWS itself: the node feeds it events, and
/// it acts through Effects. Times are passed in, never read. Several executions
/// may be in flight at once, each identified by its execution ID.
///
/// An execution's payload is `{"ros_service": ..., "request": {...},
/// "response_s3_presigned_url": ...}`: the service to call, which must be
/// allowlisted; its request (optional, default empty); and optionally a
/// presigned S3 URL for the response (see check_s3_presigned_url(); else
/// BAD_PAYLOAD). The service must become available, then answer, each within
/// its entry's `timeout_sec`; a request is sent once the service has been
/// ready for kServiceSettle. A response with a top-level boolean `success`
/// that is false fails the execution with SERVICE_REPORTED_FAILURE (reason:
/// the response's `message` string, if it has one), with the response as the
/// result if it fits. Otherwise the response is the result, or it is uploaded
/// to the URL and the result says so. Failures are reported with a code:
/// BAD_PAYLOAD, MISSING_ROS_SERVICE, NOT_ALLOWLISTED,
/// BRIDGE_ERROR, SERVICE_UNAVAILABLE, TIMEOUT, SERVICE_REPORTED_FAILURE,
/// RESPONSE_TOO_LARGE, UPLOAD_FAILED.
///
/// No execution may call a service in the bridge's namespace (self-lockout): a
/// container's load_node/unload_node (when the nodes are loaded into one there)
/// could remove the bridge's nodes, with nothing
/// left to restore them. A relative service name resolves into that namespace, so
/// it is refused too. Both are refused in the allowlist (parse_services_allowlist()).
class ServiceCommandRunner
{
public:
  /// An allowlist entry: a ROS service, and how to call it.
  struct Mapping
  {
    std::string ros_service;   ///< an absolute service name
    std::string ros_type;      ///< e.g. "std_srvs/srv/SetBool"
    int timeout_sec = 10;
  };

  using Clock = std::chrono::steady_clock;

  /// A request goes to a service only once it has been ready for this long
  /// (Effects::service_ready_since). A service that has only just become ready
  /// may not yet know the bridge's client, and drop what it is sent (measured
  /// with Nav2 and Fast DDS: up to 6 in 20 requests sent at once were lost,
  /// none after 1 s).
  static constexpr std::chrono::seconds kServiceSettle{1};

  /// A resolved execution: what to call.
  struct Call
  {
    std::string execution_id;
    std::string service_path;  ///< the service to call
    std::string ros_type;
    Json::Value request;       ///< the request message as JSON
  };

  /// How the runner acts on the world (the node supplies these). Each that can
  /// fail returns "" on success, else why.
  struct Effects
  {
    /// Build the request message for \p call, and get its service's client.
    /// Returns "" or why not; \p bad_payload is set if the reason is that the
    /// request does not fit the service's request type (the sender's fault)
    /// rather than the bridge's.
    std::function<std::string(const Call & call, bool & bad_payload)> prepare;
    /// Since when the call's service has been ready, as its client sees it
    /// (continuously); nullopt if it is not ready.
    std::function<std::optional<Clock::time_point>(
        const std::string & execution_id)> service_ready_since;
    std::function<std::string(const std::string & execution_id)> send;
    std::function<bool(const std::string & execution_id)> response_ready;
    /// Whether the ready response has a top-level boolean `success` that is
    /// false; if so, \p message gets its top-level `message` string, if any.
    std::function<bool(const std::string & execution_id, std::string & message)> service_failed;
    /// The ready response as JSON, in \p json.
    std::function<std::string(const std::string & execution_id, std::string & json)> response_json;
    /// Upload the ready response to \p url off the executor; answer with
    /// upload_done(). (Called before abandon(), so the response is still there.)
    std::function<void(const std::string & execution_id, const std::string & url)> upload;
    /// Forget the call: its request and any pending response (the client is
    /// the service's, and stays).
    std::function<void(const std::string & execution_id)> abandon;
    /// Report SUCCEEDED with \p result_json; false if it is too large to send.
    std::function<bool(const std::string & execution_id, const std::string & result_json)> respond;
    std::function<void(
        const std::string & execution_id, const std::string & code,
        const std::string & reason)> fail;
    /// Report FAILED with \p result_json; false if it is too large to send.
    std::function<bool(
        const std::string & execution_id, const std::string & code,
        const std::string & reason, const std::string & result_json)> fail_with_result;
  };

  /// \p allowlist is the services that may be called (see
  /// parse_services_allowlist(), which refuses the bridge's own namespace).
  ServiceCommandRunner(Effects effects, std::vector<Mapping> allowlist, rclcpp::Logger logger);

  const std::vector<Mapping> & allowlist() const {return allowlist_;}

  /// Executions waiting for a service or its response.
  size_t in_flight() const {return calls_.size();}

  // ---- Events ----
  void received(
    const std::string & execution_id, const std::string & payload,
    Clock::time_point now);
  /// Something may have changed for the executions in flight (a service
  /// appeared, a response arrived, a deadline passed): sends, answers and times
  /// them out.
  void tick(Clock::time_point now);
  /// The earliest deadline of the executions in flight (the owner ticks the
  /// runner then, and on the other changes), if any.
  std::optional<Clock::time_point> next_deadline() const;
  /// An upload started by Effects::upload ended.
  void upload_done(
    const std::string & execution_id, bool ok, const std::string & error, size_t bytes);

private:
  /// The entry for \p ros_service; nullptr if none.
  const Mapping * match(const std::string & ros_service) const;

  struct Pending
  {
    Call call;
    std::string upload_url;
    int timeout_sec = 10;
    bool sent = false;
    Clock::time_point deadline;
    std::optional<Clock::time_point> send_at;  // ready, waiting out kServiceSettle
  };

  // \returns true when the call is over (answered or failed).
  bool step(Pending & pending, Clock::time_point now);
  bool answer(Pending & pending);

  Effects effects_;
  rclcpp::Logger logger_;
  std::vector<Mapping> allowlist_;
  std::list<Pending> calls_;
};

/// The services in an `allowlist` array (`[{ ros_service, ros_type,
/// timeout_sec }]`, `timeout_sec` optional); a non-array gives none. An entry
/// is skipped, with a warning in \p warnings, if it is not an object, has a key
/// other than those, lacks `ros_service` or `ros_type` as a string, has a
/// `timeout_sec` that is not a positive integer, repeats an earlier entry's
/// `ros_service`, has a `ros_service` that is not an absolute name of letters,
/// digits, underscores and slashes, or names a service in \p bridge_namespace
/// or a relative one (self-lockout).
std::vector<ServiceCommandRunner::Mapping> parse_services_allowlist(
  const Json::Value & allowlist, const std::string & bridge_namespace,
  std::vector<std::string> & warnings);

}  // namespace common
}  // namespace aws_iot_bridge

#endif  // AWS_IOT_BRIDGE__COMMON__SERVICE_COMMAND_RUNNER_HPP_
