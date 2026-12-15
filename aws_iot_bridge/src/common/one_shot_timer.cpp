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

#include "aws_iot_bridge/common/one_shot_timer.hpp"

#include <algorithm>
#include <chrono>
#include <memory>
#include <utility>

#include "aws_iot_bridge/common/guarded.hpp"

namespace aws_iot_bridge
{
namespace common
{

OneShotTimer::OneShotTimer(rclcpp::Node * node, std::function<void()> fn)
: node_(node), fn_(std::move(fn))
{
}

void OneShotTimer::run_at(Clock::time_point when)
{
  if (due_ && *due_ <= when) {
    return;
  }
  due_ = when;
  if (timer_) {
    timer_->cancel();
  }
  // rclcpp timers repeat with a fixed period, so each run gets its own timer,
  // cancelled as it fires. A wall timer runs on the steady clock, like Clock.
  const auto delay = std::max(
    std::chrono::nanoseconds::zero(),
    std::chrono::duration_cast<std::chrono::nanoseconds>(when - Clock::now()));
  timer_ = node_->create_wall_timer(
    delay, [this]() {
      timer_->cancel();
      due_.reset();
      common::guarded(node_->get_logger(), "a timer", fn_);
    });
}

void OneShotTimer::cancel()
{
  if (timer_) {
    timer_->cancel();
  }
  due_.reset();
}

RetryingRequest::WakeAtFn OneShotTimer::waker(
  std::weak_ptr<ExecutorQueue> queue, std::weak_ptr<OneShotTimer> timer)
{
  return [queue, timer](Clock::time_point when) {
           if (auto q = queue.lock()) {
             q->post(
               [timer, when]() {
                 if (auto t = timer.lock()) {
                   t->run_at(when);
                 }
               });
           }
         };
}

}  // namespace common
}  // namespace aws_iot_bridge
