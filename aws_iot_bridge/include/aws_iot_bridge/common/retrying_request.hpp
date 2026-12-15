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

#ifndef AWS_IOT_BRIDGE__COMMON__RETRYING_REQUEST_HPP_
#define AWS_IOT_BRIDGE__COMMON__RETRYING_REQUEST_HPP_

#include <chrono>
#include <functional>
#include <mutex>

namespace aws_iot_bridge
{
namespace common
{

/// A request/reply exchange over MQTT (a shadow `get`, a Jobs `$next` get).
///
/// The reply arrives on a topic we subscribe to, and the broker only delivers it
/// if that subscription is already live. So a request is sent only while
/// `ready()` is true (its reply subscriptions are acknowledged and the
/// connection is up), and is repeated with back-off until `stop()`: the
/// repeat covers a transport that cannot see the SUBACK, a reply lost with the
/// connection, and any other unexpected loss. The request must be safe to send
/// more than once.
///
/// tick() sends when the request is due. Nothing polls it: the request asks to
/// be ticked, through \p wake_at, when it will be due (a new round, the next
/// repeat), and notify_ready() asks for a tick when ready() may have become
/// true (its reply subscriptions were acknowledged). restart() begins a new
/// round (startup, after a reconnect); stop() ends it (the request was
/// answered). tick() and restart()/stop()/notify_ready() may run on different
/// threads, and \p wake_at is called on any of them. `send` runs on the thread
/// calling tick(). Time comes from \p now (tests pass a fake clock).
class RetryingRequest
{
public:
  using Clock = std::chrono::steady_clock;
  using ReadyFn = std::function<bool()>;
  /// \p attempt is 0 for the first send of a round, then 1, 2, ...
  using SendFn = std::function<void(unsigned attempt)>;
  using NowFn = std::function<Clock::time_point()>;
  /// Call tick() at or after the given time (owners: a OneShotTimer).
  /// Thread-safe; a later call may come before an earlier one is due.
  using WakeAtFn = std::function<void(Clock::time_point)>;

  RetryingRequest(
    ReadyFn ready, SendFn send, WakeAtFn wake_at,
    std::chrono::milliseconds first_delay = std::chrono::seconds(2),
    std::chrono::milliseconds max_delay = std::chrono::seconds(60),
    NowFn now = Clock::now);

  /// A new round is needed: the next tick() sends as soon as ready(), or once
  /// \p delay has passed if that is longer.
  void restart(std::chrono::milliseconds delay = std::chrono::milliseconds::zero());

  /// The request was answered: tick() sends nothing until restart().
  void stop();

  /// ready() may have become true: ask for a tick now, unless stopped.
  void notify_ready();

  /// Send if the round is not stopped, ready() and the request is due.
  void tick() {tick(now_());}
  void tick(Clock::time_point now);

private:
  std::chrono::milliseconds delay_after(unsigned attempt) const;

  ReadyFn ready_;
  SendFn send_;
  WakeAtFn wake_at_;
  std::chrono::milliseconds first_delay_;
  std::chrono::milliseconds max_delay_;
  NowFn now_;

  mutable std::mutex mutex_;
  bool stopped_ = false;
  unsigned attempts_ = 0;  // sent so far this round
  Clock::time_point next_due_{};  // nothing is sent before this
};

}  // namespace common
}  // namespace aws_iot_bridge

#endif  // AWS_IOT_BRIDGE__COMMON__RETRYING_REQUEST_HPP_
