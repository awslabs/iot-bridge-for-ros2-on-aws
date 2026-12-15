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

#ifndef AWS_IOT_BRIDGE__COMMON__RATE_LIMITER_HPP_
#define AWS_IOT_BRIDGE__COMMON__RATE_LIMITER_HPP_

#include <chrono>

namespace aws_iot_bridge
{
namespace common
{

/// Minimum-interval rate limiter for `throttle_hz` on from_ros_topic mappings.
///
/// Clock type is a template parameter so tests inject a fake clock and assert
/// throttle behavior deterministically (no real sleeping). Defaults to a steady
/// clock in production.
///
/// A rate of <= 0 means "unlimited" — allow() always returns true.
template<typename Clock = std::chrono::steady_clock>
class RateLimiter
{
public:
  using TimePoint = typename Clock::time_point;

  RateLimiter() = default;

  /// \param hz Maximum allowed rate in Hz. <= 0 disables throttling.
  explicit RateLimiter(double hz)
  {
    set_rate(hz);
  }

  void set_rate(double hz)
  {
    if (hz <= 0.0) {
      unlimited_ = true;
      min_interval_ = std::chrono::nanoseconds::zero();
    } else {
      unlimited_ = false;
      min_interval_ = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::duration<double>(1.0 / hz));
    }
  }

  /// Returns true if an event at \p now is allowed under the rate limit,
  /// recording it as the last-passed time. Returns false (and records nothing)
  /// if it arrives too soon after the previous allowed event.
  bool allow(TimePoint now)
  {
    if (unlimited_) {
      return true;
    }
    if (!have_last_ || (now - last_) >= min_interval_) {
      last_ = now;
      have_last_ = true;
      return true;
    }
    return false;
  }

  /// Convenience overload using the real clock.
  bool allow() {return allow(Clock::now());}

private:
  bool unlimited_ = true;
  std::chrono::nanoseconds min_interval_ = std::chrono::nanoseconds::zero();
  TimePoint last_{};
  bool have_last_ = false;
};

}  // namespace common
}  // namespace aws_iot_bridge

#endif  // AWS_IOT_BRIDGE__COMMON__RATE_LIMITER_HPP_
