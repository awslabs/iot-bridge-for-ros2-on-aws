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

#include "aws_iot_bridge/common/retrying_request.hpp"

#include <algorithm>
#include <mutex>
#include <utility>

namespace aws_iot_bridge
{
namespace common
{

RetryingRequest::RetryingRequest(
  ReadyFn ready, SendFn send, WakeAtFn wake_at, std::chrono::milliseconds first_delay,
  std::chrono::milliseconds max_delay, NowFn now)
: ready_(std::move(ready)), send_(std::move(send)), wake_at_(std::move(wake_at)),
  first_delay_(first_delay), max_delay_(max_delay), now_(std::move(now))
{
  if (!wake_at_) {
    wake_at_ = [](Clock::time_point) {};
  }
}

void RetryingRequest::restart(std::chrono::milliseconds delay)
{
  Clock::time_point due;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    stopped_ = false;
    attempts_ = 0;
    next_due_ = Clock::time_point{};  // due at once
    if (delay > std::chrono::milliseconds::zero()) {
      next_due_ = now_() + delay;
    }
    due = std::max(next_due_, now_());
  }
  wake_at_(due);
}

void RetryingRequest::stop()
{
  std::lock_guard<std::mutex> lock(mutex_);
  stopped_ = true;
}

void RetryingRequest::notify_ready()
{
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (stopped_) {
      return;
    }
  }
  wake_at_(now_());
}

std::chrono::milliseconds RetryingRequest::delay_after(unsigned attempt) const
{
  auto delay = first_delay_;
  for (unsigned i = 0; i < attempt && delay < max_delay_; ++i) {
    delay *= 2;
  }
  return std::min(delay, max_delay_);
}

void RetryingRequest::tick(Clock::time_point now)
{
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (stopped_) {
      return;
    }
  }
  // ready() is called without the lock held: it queries the transport. While
  // not ready, nothing is scheduled: notify_ready() asks for the next tick.
  if (!ready_()) {
    return;
  }
  unsigned attempt = 0;
  bool send = false;
  Clock::time_point wake;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (stopped_) {
      return;
    }
    if (now >= next_due_) {
      send = true;
      attempt = attempts_++;
      next_due_ = now + delay_after(attempt);
    }
    wake = next_due_;  // not due yet, or the repeat if this send goes unanswered
  }
  if (send) {
    send_(attempt);
  }
  wake_at_(wake);
}

}  // namespace common
}  // namespace aws_iot_bridge
