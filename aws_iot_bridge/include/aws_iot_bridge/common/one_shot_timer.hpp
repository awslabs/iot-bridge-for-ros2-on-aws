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

#ifndef AWS_IOT_BRIDGE__COMMON__ONE_SHOT_TIMER_HPP_
#define AWS_IOT_BRIDGE__COMMON__ONE_SHOT_TIMER_HPP_

#include <chrono>
#include <functional>
#include <memory>
#include <optional>

#include "aws_iot_bridge/common/executor_queue.hpp"
#include "aws_iot_bridge/common/retrying_request.hpp"
#include "rclcpp/rclcpp.hpp"

namespace aws_iot_bridge
{
namespace common
{

/// Runs a function once, at a given time, on the node's executor thread: the
/// wake-ups a RetryingRequest (or a client built on one) asks for, instead of
/// a timer that polls. Only the earliest pending time counts: asking for a
/// later one while an earlier is pending changes nothing (the function, when it
/// runs, asks again for whatever is still ahead). Executor thread only, apart
/// from waker().
class OneShotTimer
{
public:
  using Clock = RetryingRequest::Clock;

  OneShotTimer(rclcpp::Node * node, std::function<void()> fn);

  OneShotTimer(const OneShotTimer &) = delete;
  OneShotTimer & operator=(const OneShotTimer &) = delete;

  /// Run the function at \p when (at once if it has passed), unless it is
  /// already due to run no later than that.
  void run_at(Clock::time_point when);
  void cancel();

  /// A WakeAtFn that may be called from any thread: it hands the time to
  /// \p timer's run_at() through \p queue. Does nothing once either is gone.
  static RetryingRequest::WakeAtFn waker(
    std::weak_ptr<ExecutorQueue> queue, std::weak_ptr<OneShotTimer> timer);

private:
  rclcpp::Node * node_;
  std::function<void()> fn_;
  rclcpp::TimerBase::SharedPtr timer_;
  std::optional<Clock::time_point> due_;
};

}  // namespace common
}  // namespace aws_iot_bridge

#endif  // AWS_IOT_BRIDGE__COMMON__ONE_SHOT_TIMER_HPP_
