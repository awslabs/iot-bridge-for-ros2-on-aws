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

#ifndef AWS_IOT_BRIDGE__COMMON__SHADOW_CLIENT_HPP_
#define AWS_IOT_BRIDGE__COMMON__SHADOW_CLIENT_HPP_

#include <chrono>
#include <functional>
#include <memory>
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

/// Minimal named-shadow client over the abstract Transport's reserved topics:
///   $aws/things/T/shadow/name/S/get                 -> publish empty to request
///   $aws/things/T/shadow/name/S/get/accepted        <- full shadow document
///   $aws/things/T/shadow/name/S/get/rejected        <- error (e.g. 404 no shadow)
///   $aws/things/T/shadow/name/S/update              -> publish reported state
///   $aws/things/T/shadow/name/S/update/accepted     <- update applied (echoes clientToken)
///   $aws/things/T/shadow/name/S/update/delta        <- desired != reported
///   $aws/things/T/shadow/name/S/update/rejected     <- update refused (logged)
///
/// Callbacks run on the TRANSPORT thread (hand work to the executor). The
/// destructor unsubscribes, and the transport guarantees no callback is running
/// once it returns, so owners may destroy a ShadowClient at any time.
///
/// The reply topics are subscribed with `+` for the shadow's name
/// (`$aws/things/T/shadow/name/+/get/accepted`, ...), so all ShadowClients of a
/// process share five broker subscriptions; each passes on only the messages
/// of its own shadow.
///
/// Rejections are logged: update/rejected at WARN (oversize, bad JSON, version
/// conflict...), get/rejected at DEBUG for 404 (shadow not created yet — the
/// normal first-run case) and WARN otherwise.
///
/// fetch() requests the shadow. The get is sent only once the five reply
/// subscriptions are acknowledged (otherwise the broker has no live
/// subscription to deliver the reply to), and repeated with back-off until AWS
/// answers: get/accepted, or get/rejected 404 (no shadow yet). Any other
/// rejection is logged and retried. It is not fetched again after a reconnect:
/// the owner decides when to fetch. Nothing is fetched before fetch().
class ShadowClient
{
public:
  using JsonCallback = std::function<void(const std::string & payload)>;

  /// \p wake_at is how the client asks its owner for a tick() (see
  /// RetryingRequest); a client that never requests the shadow needs none.
  /// \p first_retry_delay is the wait before the first repeat of an unanswered
  /// get; it doubles each time up to a minute. Time comes from \p now (tests
  /// pass a fake clock).
  ShadowClient(
    transport::Transport::SharedPtr transport,
    const std::string & thing_name,
    const std::string & shadow_name,
    const rclcpp::Logger & logger = rclcpp::get_logger("aws_iot_bridge.shadow"),
    RetryingRequest::WakeAtFn wake_at = {},
    std::chrono::milliseconds first_retry_delay = std::chrono::seconds(2),
    RetryingRequest::NowFn now = RetryingRequest::Clock::now);
  ~ShadowClient();

  ShadowClient(const ShadowClient &) = delete;
  ShadowClient & operator=(const ShadowClient &) = delete;

  /// Register handlers. Set these before subscribe().
  void on_get_accepted(JsonCallback cb) {on_get_accepted_ = std::move(cb);}
  void on_delta(JsonCallback cb) {on_delta_ = std::move(cb);}
  void on_get_rejected(JsonCallback cb) {on_get_rejected_ = std::move(cb);}
  /// update/accepted: AWS applied an update. Its clientToken (client_token_of)
  /// tells which one, if the update carried one.
  void on_update_accepted(JsonCallback cb) {on_update_accepted_ = std::move(cb);}

  /// Subscribe to get/accepted, get/rejected, update/accepted, update/delta,
  /// update/rejected (the shared `+` filters).
  /// Idempotent.
  void subscribe();

  /// subscribe(), then request the shadow as described above. The owner calls
  /// tick() when asked through wake_at, which sends the request and its
  /// repeats.
  void fetch();
  void tick();

  /// True when all five subscriptions are acknowledged (see Transport::is_acked).
  bool acked() const;

  /// Publish an empty message to the get topic to request current state.
  void get();

  /// True if \p get_rejected_payload is a 404 (the shadow does not exist).
  static bool is_not_found(const std::string & get_rejected_payload);

  /// Publish {"state":{"reported":<reported_state_json>}} to the update topic,
  /// with "clientToken" if \p client_token is not empty (AWS echoes it in the
  /// update/accepted or update/rejected reply).
  void report(const std::string & reported_state_json, const std::string & client_token = "");

  /// The clientToken of an update/accepted or update/rejected reply, or "".
  static std::string client_token_of(const std::string & reply_payload);

private:
  void handle_get_rejected(const std::string & payload);
  void handle_update_rejected(const std::string & payload);

  transport::Transport::SharedPtr transport_;
  std::string thing_name_;
  std::string shadow_name_;
  rclcpp::Logger logger_;

  std::string base_;               // $aws/things/T/shadow/name/S
  std::string get_topic_;
  std::string get_accepted_topic_;
  std::string get_rejected_topic_;
  std::string update_topic_;
  std::string update_accepted_topic_;
  std::string update_delta_topic_;
  std::string update_rejected_topic_;
  std::string filter_base_;        // $aws/things/T/shadow/name/+ (shared by all clients)

  JsonCallback on_get_accepted_;
  JsonCallback on_update_accepted_;
  JsonCallback on_get_rejected_;
  JsonCallback on_delta_;

  std::vector<transport::SubscriptionId> subscriptions_;

  RetryingRequest request_;
  transport::SubscriptionId acked_cb_ = 0;
};

}  // namespace common
}  // namespace aws_iot_bridge

#endif  // AWS_IOT_BRIDGE__COMMON__SHADOW_CLIENT_HPP_
