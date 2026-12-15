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
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "aws_iot_bridge/common/executor_queue.hpp"
#include "aws_iot_bridge/common/http_put.hpp"
#include "aws_iot_bridge/common/upload_worker.hpp"
#include "rclcpp/rclcpp.hpp"

using aws_iot_bridge::common::ExecutorQueue;
using aws_iot_bridge::common::HttpPutResult;
using aws_iot_bridge::common::UploadWorker;
using namespace std::chrono_literals;

namespace
{
HttpPutResult succeeded()
{
  HttpPutResult r;
  r.ok = true;
  r.http_status = 200;
  return r;
}
}  // namespace

class UploadWorkerTest : public ::testing::Test
{
protected:
  void SetUp() override
  {
    node_ = std::make_shared<rclcpp::Node>("upload_worker_test");
    queue_ = std::make_shared<ExecutorQueue>(node_.get());
    worker_ = std::make_unique<UploadWorker>(queue_);
  }
  void TearDown() override
  {
    worker_.reset();
    queue_.reset();
    node_.reset();
  }

  // Run what the workers have handed back, as the executor would, until \p done.
  bool drain_until(const std::function<bool()> & done, std::chrono::milliseconds limit = 5s)
  {
    const auto end = std::chrono::steady_clock::now() + limit;
    while (std::chrono::steady_clock::now() < end) {
      queue_->drain();
      if (done()) {
        return true;
      }
      std::this_thread::sleep_for(5ms);
    }
    return false;
  }

  std::shared_ptr<rclcpp::Node> node_;
  ExecutorQueue::SharedPtr queue_;
  std::unique_ptr<UploadWorker> worker_;
};

TEST_F(UploadWorkerTest, JobRunsOffTheCallerAndDoneRunsOnIt)
{
  const auto caller = std::this_thread::get_id();
  std::thread::id job_thread;
  std::thread::id done_thread;
  bool done_called = false;
  HttpPutResult seen;

  worker_->submit(
    [&](const std::atomic<bool> &) {
      job_thread = std::this_thread::get_id();
      return succeeded();
    },
    [&](const HttpPutResult & r) {
      done_thread = std::this_thread::get_id();
      done_called = true;
      seen = r;
    });

  ASSERT_TRUE(drain_until([&] {return done_called;}));
  EXPECT_NE(job_thread, caller);
  EXPECT_EQ(done_thread, caller);
  EXPECT_TRUE(seen.ok);
  EXPECT_EQ(seen.http_status, 200);
}

TEST_F(UploadWorkerTest, JobsRunOneAtATimeInOrder)
{
  std::mutex m;
  std::vector<std::string> events;
  std::atomic<bool> release_first{false};
  std::atomic<int> running{0};
  std::atomic<int> max_running{0};
  int done_count = 0;

  auto job = [&](const std::string & name, const std::atomic<bool> * hold) {
      return [&, name, hold](const std::atomic<bool> &) {
               const int now = ++running;
               int prev = max_running.load();
               while (now > prev && !max_running.compare_exchange_weak(prev, now)) {}
               {
                 std::lock_guard<std::mutex> lock(m);
                 events.push_back("start " + name);
               }
               while (hold != nullptr && !hold->load()) {
                 std::this_thread::sleep_for(5ms);
               }
               --running;
               return succeeded();
             };
    };
  auto done = [&](const std::string & name) {
      return [&, name](const HttpPutResult &) {
               std::lock_guard<std::mutex> lock(m);
               events.push_back("done " + name);
               ++done_count;
             };
    };

  worker_->submit(job("a", &release_first), done("a"));
  worker_->submit(job("b", nullptr), done("b"));

  // b waits behind a.
  std::this_thread::sleep_for(100ms);
  queue_->drain();
  {
    std::lock_guard<std::mutex> lock(m);
    EXPECT_EQ(events, std::vector<std::string>({"start a"}));
  }

  release_first = true;
  ASSERT_TRUE(drain_until([&] {return done_count == 2;}));
  EXPECT_EQ(
    events, std::vector<std::string>({"start a", "done a", "start b", "done b"}));
  EXPECT_EQ(max_running.load(), 1);
}

TEST_F(UploadWorkerTest, FailureIsPassedToDone)
{
  bool done_called = false;
  HttpPutResult seen;
  worker_->submit(
    [](const std::atomic<bool> &) {
      HttpPutResult r;
      r.http_status = 403;
      r.error = "denied";
      return r;
    },
    [&](const HttpPutResult & r) {
      seen = r;
      done_called = true;
    });
  ASSERT_TRUE(drain_until([&] {return done_called;}));
  EXPECT_FALSE(seen.ok);
  EXPECT_EQ(seen.http_status, 403);
  EXPECT_EQ(seen.error, "denied");
}

TEST_F(UploadWorkerTest, DestroyingCancelsTheRunningJobAndDropsTheQueued)
{
  std::atomic<bool> started{false};
  std::atomic<bool> saw_cancel{false};
  std::atomic<bool> second_ran{false};
  bool any_done = false;

  worker_->submit(
    [&](const std::atomic<bool> & cancel) {
      started = true;
      const auto end = std::chrono::steady_clock::now() + 10s;
      while (!cancel.load() && std::chrono::steady_clock::now() < end) {
        std::this_thread::sleep_for(5ms);
      }
      saw_cancel = cancel.load();
      return HttpPutResult{};
    },
    [&](const HttpPutResult &) {any_done = true;});
  worker_->submit(
    [&](const std::atomic<bool> &) {
      second_ran = true;
      return succeeded();
    },
    [&](const HttpPutResult &) {any_done = true;});
  while (!started) {
    std::this_thread::sleep_for(5ms);
  }

  const auto before = std::chrono::steady_clock::now();
  worker_.reset();
  EXPECT_LT(std::chrono::steady_clock::now() - before, 2s);
  EXPECT_TRUE(saw_cancel);
  EXPECT_FALSE(second_ran);

  queue_->drain();
  EXPECT_FALSE(any_done);
}

// A job that throws (on the worker thread) fails its upload, with the reason,
// and the next upload still runs.
TEST_F(UploadWorkerTest, AJobThatThrowsFailsItsUpload)
{
  std::vector<HttpPutResult> results;
  worker_->submit(
    [](const std::atomic<bool> &) -> HttpPutResult {throw std::runtime_error("out of memory");},
    [&](const HttpPutResult & r) {results.push_back(r);});
  worker_->submit(
    [](const std::atomic<bool> &) {return succeeded();},
    [&](const HttpPutResult & r) {results.push_back(r);});
  ASSERT_TRUE(drain_until([&] {return results.size() == 2;}));
  EXPECT_FALSE(results[0].ok);
  EXPECT_NE(results[0].error.find("out of memory"), std::string::npos) << results[0].error;
  EXPECT_TRUE(results[1].ok);
}
