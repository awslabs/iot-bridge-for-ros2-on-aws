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

#include <gtest/gtest.h>

#include <chrono>

#include "aws_iot_bridge/common/rate_limiter.hpp"

using aws_iot_bridge::common::RateLimiter;

// A manually-advanced clock so throttle behavior is deterministic (no sleeping).
struct FakeClock
{
  using duration = std::chrono::nanoseconds;
  using rep = duration::rep;
  using period = duration::period;
  using time_point = std::chrono::time_point<FakeClock, duration>;
  static constexpr bool is_steady = true;

  static time_point current;
  static time_point now() {return current;}
};
FakeClock::time_point FakeClock::current{};

namespace
{
FakeClock::time_point at_ms(int64_t ms)
{
  return FakeClock::time_point{std::chrono::milliseconds(ms)};
}
}  // namespace

TEST(RateLimiter, UnlimitedWhenRateNonPositive)
{
  RateLimiter<FakeClock> rl(0.0);
  EXPECT_TRUE(rl.allow(at_ms(0)));
  EXPECT_TRUE(rl.allow(at_ms(0)));  // same instant, still allowed
  RateLimiter<FakeClock> rl2(-5.0);
  EXPECT_TRUE(rl2.allow(at_ms(0)));
}

TEST(RateLimiter, FirstEventAlwaysAllowed)
{
  RateLimiter<FakeClock> rl(1.0);  // 1 Hz -> 1000 ms interval
  EXPECT_TRUE(rl.allow(at_ms(5000)));
}

TEST(RateLimiter, BlocksWithinIntervalAllowsAfter)
{
  RateLimiter<FakeClock> rl(2.0);  // 2 Hz -> 500 ms interval
  EXPECT_TRUE(rl.allow(at_ms(0)));      // first: allowed
  EXPECT_FALSE(rl.allow(at_ms(100)));   // +100ms: too soon
  EXPECT_FALSE(rl.allow(at_ms(499)));   // +499ms: still too soon
  EXPECT_TRUE(rl.allow(at_ms(500)));    // +500ms: allowed (boundary inclusive)
  EXPECT_FALSE(rl.allow(at_ms(900)));   // +400ms from last pass: too soon
  EXPECT_TRUE(rl.allow(at_ms(1000)));   // +500ms from last pass: allowed
}

TEST(RateLimiter, BlockedEventsDoNotResetTheClock)
{
  RateLimiter<FakeClock> rl(1.0);  // 1000 ms
  EXPECT_TRUE(rl.allow(at_ms(0)));
  EXPECT_FALSE(rl.allow(at_ms(900)));   // blocked; must not become the new "last"
  EXPECT_TRUE(rl.allow(at_ms(1000)));   // 1000ms after the ALLOWED event, not the blocked one
}
