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
#include <vector>

#include "aws_iot_bridge/common/retrying_request.hpp"

using aws_iot_bridge::common::RetryingRequest;
using namespace std::chrono_literals;

namespace
{
using Clock = RetryingRequest::Clock;

struct Harness
{
  Clock::time_point t0 = Clock::now();
  Clock::time_point now = t0;  // what the request reads as the time
  bool ready = true;
  std::vector<unsigned> sent;  // attempt number of each send
  std::vector<Clock::time_point> wakes;  // each tick asked for
  RetryingRequest request{
    [this]() {return ready;}, [this](unsigned attempt) {sent.push_back(attempt);},
    [this](Clock::time_point when) {wakes.push_back(when);}, 2s, 60s, [this]() {return now;}};
};
}  // namespace

TEST(RetryingRequestTest, SendsOnTheFirstTickWhenReady)
{
  Harness h;
  h.request.tick(h.t0);
  ASSERT_EQ(h.sent.size(), 1u);
  EXPECT_EQ(h.sent[0], 0u);
}

TEST(RetryingRequestTest, SendsNothingWhileNotReady)
{
  Harness h;
  h.ready = false;
  for (int i = 0; i < 10; ++i) {
    h.request.tick(h.t0 + std::chrono::seconds(i * 10));
  }
  EXPECT_TRUE(h.sent.empty());

  h.ready = true;  // the subscriptions are acknowledged
  h.request.tick(h.t0 + 100s);
  EXPECT_EQ(h.sent.size(), 1u);
}

TEST(RetryingRequestTest, RepeatsWithDoublingDelay)
{
  Harness h;
  h.request.tick(h.t0);         // attempt 0
  h.request.tick(h.t0 + 1s);    // not yet due
  h.request.tick(h.t0 + 2s);    // attempt 1 (after 2 s)
  h.request.tick(h.t0 + 5s);    // not yet due: next at +2s + 4s
  h.request.tick(h.t0 + 6s);    // attempt 2
  h.request.tick(h.t0 + 13s);   // not yet due: next at +6s + 8s
  h.request.tick(h.t0 + 14s);   // attempt 3
  EXPECT_EQ(h.sent, (std::vector<unsigned>{0, 1, 2, 3}));
}

TEST(RetryingRequestTest, DelayStopsGrowingAtTheMaximum)
{
  Harness h;
  auto now = h.t0;
  h.request.tick(now);
  for (int i = 0; i < 10; ++i) {  // delays 2, 4, 8, ... reach the 60 s cap
    now += 60s;
    h.request.tick(now);
  }
  const auto sent = h.sent.size();

  h.request.tick(now + 59s);  // still inside the capped delay
  EXPECT_EQ(h.sent.size(), sent);
  h.request.tick(now + 60s);  // uncapped, the delay would be over an hour by now
  EXPECT_EQ(h.sent.size(), sent + 1);
}

TEST(RetryingRequestTest, StopEndsTheRound)
{
  Harness h;
  h.request.tick(h.t0);
  h.request.stop();
  h.request.tick(h.t0 + 10s);
  h.request.tick(h.t0 + 100s);
  EXPECT_EQ(h.sent.size(), 1u);
}

TEST(RetryingRequestTest, RestartBeginsANewRoundImmediately)
{
  Harness h;
  h.request.tick(h.t0);
  h.request.tick(h.t0 + 2s);
  h.request.stop();

  h.request.restart();  // e.g. the connection came back
  h.request.tick(h.t0 + 3s);  // due at once, and the attempt count starts over
  EXPECT_EQ(h.sent, (std::vector<unsigned>{0, 1, 0}));
}

// A restart during a round that was never answered also begins afresh.
TEST(RetryingRequestTest, RestartWithoutAnAnswerResetsTheBackOff)
{
  Harness h;
  h.request.tick(h.t0);
  h.request.tick(h.t0 + 2s);
  h.request.tick(h.t0 + 6s);
  h.request.restart();
  h.request.tick(h.t0 + 6s);
  EXPECT_EQ(h.sent, (std::vector<unsigned>{0, 1, 2, 0}));
}

TEST(RetryingRequestTest, ReadinessIsRecheckedAtEveryRepeat)
{
  Harness h;
  h.request.tick(h.t0);
  h.ready = false;  // the connection dropped
  h.request.tick(h.t0 + 30s);
  EXPECT_EQ(h.sent.size(), 1u);
  h.ready = true;
  h.request.tick(h.t0 + 31s);
  EXPECT_EQ(h.sent.size(), 2u);
}

TEST(RetryingRequestTest, RestartWithDelayWaitsBeforeTheFirstSend)
{
  Harness h;
  h.request.restart(5s);
  h.request.tick(h.t0 + 4s);
  EXPECT_TRUE(h.sent.empty());
  h.request.tick(h.t0 + 6s);
  EXPECT_EQ(h.sent, (std::vector<unsigned>{0}));
}

// ---- When it asks to be ticked ----
TEST(RetryingRequestTest, AsksForATickWhenTheRepeatIsDue)
{
  Harness h;
  h.request.tick(h.t0);
  ASSERT_FALSE(h.wakes.empty());
  EXPECT_EQ(h.wakes.back(), h.t0 + 2s);
  h.request.tick(h.t0 + 1s);  // woken early: asks again for the same time
  EXPECT_EQ(h.wakes.back(), h.t0 + 2s);
  h.request.tick(h.t0 + 2s);
  EXPECT_EQ(h.wakes.back(), h.t0 + 2s + 4s);
}

TEST(RetryingRequestTest, RestartAsksForATickAtOnceOrAfterItsDelay)
{
  Harness h;
  h.request.restart();
  EXPECT_EQ(h.wakes, (std::vector<Clock::time_point>{h.t0}));
  h.request.restart(5s);
  EXPECT_EQ(h.wakes.back(), h.t0 + 5s);
}

// While not ready nothing is scheduled: the acknowledgement asks for the tick.
TEST(RetryingRequestTest, NotReadyWaitsToBeNotified)
{
  Harness h;
  h.ready = false;
  h.request.restart();
  h.wakes.clear();
  h.request.tick(h.t0);
  EXPECT_TRUE(h.wakes.empty());

  h.now = h.t0 + 1s;
  h.request.notify_ready();
  EXPECT_EQ(h.wakes, (std::vector<Clock::time_point>{h.t0 + 1s}));
}

TEST(RetryingRequestTest, StoppedRequestAsksForNothing)
{
  Harness h;
  h.request.tick(h.t0);
  h.request.stop();
  h.wakes.clear();
  h.request.notify_ready();
  h.request.tick(h.t0 + 10s);
  EXPECT_TRUE(h.wakes.empty());
}
