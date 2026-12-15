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

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <stdexcept>
#include <thread>

#include "aws_iot_bridge/common/executor_queue.hpp"
#include "aws_iot_bridge/common/one_shot_timer.hpp"
#include "rclcpp/rclcpp.hpp"

using aws_iot_bridge::common::ExecutorQueue;
using aws_iot_bridge::common::OneShotTimer;
using Clock = OneShotTimer::Clock;
using namespace std::chrono_literals;

// OneShotTimer wraps an rclcpp wall timer, so these spin a real executor for
// a few tens of milliseconds.
class OneShotTimerTest : public ::testing::Test
{
protected:
  OneShotTimerTest()
  {
    exec_.add_node(node_);
  }

  // Spins for \p duration, or until \p done.
  void spin_for(std::chrono::milliseconds duration, const std::function<bool()> & done = {})
  {
    const auto end = Clock::now() + duration;
    while (Clock::now() < end && !(done && done())) {
      exec_.spin_some();
      std::this_thread::sleep_for(1ms);
    }
  }

  std::shared_ptr<rclcpp::Node> node_ = std::make_shared<rclcpp::Node>("one_shot_timer_test");
  rclcpp::executors::SingleThreadedExecutor exec_;
  int runs_ = 0;
  Clock::time_point ran_at_{};
  OneShotTimer timer_{node_.get(), [this]() {++runs_; ran_at_ = Clock::now();}};
};

TEST_F(OneShotTimerTest, RunsOnceAtTheGivenTime)
{
  const auto when = Clock::now() + 30ms;
  timer_.run_at(when);
  spin_for(2s, [this] {return runs_ > 0;});
  ASSERT_EQ(runs_, 1);
  EXPECT_GE(ran_at_, when);
  spin_for(60ms);
  EXPECT_EQ(runs_, 1) << "ran again";
}

TEST_F(OneShotTimerTest, TimeThatHasPassedRunsAtOnce)
{
  timer_.run_at(Clock::now() - 1s);
  spin_for(2s, [this] {return runs_ > 0;});
  EXPECT_EQ(runs_, 1);
}

// Thrown out of a timer callback, it would end the process.
TEST_F(OneShotTimerTest, AnExceptionFromTheFunctionDoesNotLeaveTheExecutor)
{
  int throws = 0;
  OneShotTimer throwing(
    node_.get(), [&throws]() {
      ++throws;
      throw std::runtime_error("boom");
    });
  throwing.run_at(Clock::now());
  EXPECT_NO_THROW(spin_for(2s, [&throws] {return throws > 0;}));
  EXPECT_EQ(throws, 1);

  throwing.run_at(Clock::now());  // still usable
  EXPECT_NO_THROW(spin_for(2s, [&throws] {return throws > 1;}));
  EXPECT_EQ(throws, 2);
}

TEST_F(OneShotTimerTest, AnEarlierTimeReplacesALaterOne)
{
  const auto start = Clock::now();
  timer_.run_at(start + 10s);
  timer_.run_at(start + 20ms);
  spin_for(2s, [this] {return runs_ > 0;});
  ASSERT_EQ(runs_, 1);
  EXPECT_LT(ran_at_, start + 10s);
}

TEST_F(OneShotTimerTest, ALaterTimeDoesNotPostponeAnEarlierOne)
{
  const auto start = Clock::now();
  timer_.run_at(start + 20ms);
  timer_.run_at(start + 10s);
  spin_for(2s, [this] {return runs_ > 0;});
  EXPECT_EQ(runs_, 1);
}

TEST_F(OneShotTimerTest, CancelledRunDoesNotHappen)
{
  timer_.run_at(Clock::now() + 10ms);
  timer_.cancel();
  spin_for(60ms);
  EXPECT_EQ(runs_, 0);
}

TEST_F(OneShotTimerTest, TheFunctionMayAskForTheNextRun)
{
  std::shared_ptr<OneShotTimer> again;
  int runs = 0;
  again = std::make_shared<OneShotTimer>(
    node_.get(), [&]() {
      if (++runs < 3) {
        again->run_at(Clock::now() + 5ms);
      }
    });
  again->run_at(Clock::now());
  spin_for(2s, [&] {return runs == 3;});
  EXPECT_EQ(runs, 3);
}

// The clients ask for wake-ups from the transport thread.
TEST_F(OneShotTimerTest, WakerMayBeCalledFromAnyThread)
{
  auto queue = std::make_shared<ExecutorQueue>(node_.get());
  std::atomic<int> runs{0};
  auto timer = std::make_shared<OneShotTimer>(node_.get(), [&]() {++runs;});
  const auto wake = OneShotTimer::waker(queue, timer);
  std::thread([&]() {wake(Clock::now());}).join();
  spin_for(2s, [&] {return runs > 0;});
  EXPECT_EQ(runs, 1);

  timer.reset();
  std::thread([&]() {wake(Clock::now());}).join();
  EXPECT_NO_THROW(spin_for(30ms));
}
