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

#ifndef AWS_IOT_BRIDGE__COMMON__SERIAL_WORKER_HPP_
#define AWS_IOT_BRIDGE__COMMON__SERIAL_WORKER_HPP_

#include <atomic>
#include <cstddef>
#include <deque>
#include <exception>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <utility>

#include "aws_iot_bridge/common/executor_queue.hpp"

namespace aws_iot_bridge
{
namespace common
{

/// Runs jobs one at a time on a worker thread, in the order submitted, so slow
/// work (a network transfer, a walk of a slow disk) never holds the executor
/// thread that every node in the process shares. When a job ends, its Result is
/// handed back to the executor through the node's ExecutorQueue, where the
/// caller's `done` runs.
///
/// submit() and the `done` callbacks run on the executor thread; `job` runs on
/// the worker thread and must give up promptly once `cancel` is true. A job
/// that throws gives the Result made by the constructor's `on_exception` from
/// the exception's message ("unknown error" if it has none). Destroying the
/// worker cancels the job in progress, waits for it to return, and drops the
/// queued ones without calling their `done`.
template<typename Result>
class SerialWorker
{
public:
  using Job = std::function<Result(const std::atomic<bool> & cancel)>;
  using Done = std::function<void(const Result & result)>;
  using OnException = std::function<Result(const std::string & what)>;

  SerialWorker(ExecutorQueue::SharedPtr queue, OnException on_exception)
  : queue_(std::move(queue)), on_exception_(std::move(on_exception))
  {
  }

  ~SerialWorker()
  {
    cancel_ = true;
    if (worker_.joinable()) {
      worker_.join();
    }
  }

  SerialWorker(const SerialWorker &) = delete;
  SerialWorker & operator=(const SerialWorker &) = delete;

  /// Queue \p job; \p done is called with its result.
  void submit(Job job, Done done)
  {
    entries_.push_back(Entry{std::move(job), std::move(done)});
    start_next();
  }

private:
  struct Entry
  {
    Job job;
    Done done;
  };

  void start_next()
  {
    if (running_ || entries_.empty()) {
      return;
    }
    if (worker_.joinable()) {
      worker_.join();  // the previous job's thread, already finished
    }
    running_ = true;
    Job job = entries_.front().job;
    std::weak_ptr<ExecutorQueue> weak_queue = queue_;
    std::weak_ptr<void> weak_alive = alive_;
    worker_ = std::thread(
      [this, job, weak_queue, weak_alive]() {
        // An exception here would end the process (std::terminate).
        Result result;
        try {
          result = job(cancel_);
        } catch (const std::exception & e) {
          result = on_exception_(e.what());
        } catch (...) {
          result = on_exception_("unknown error");
        }
        if (auto q = weak_queue.lock()) {
          q->post(
            [this, result, weak_alive]() {
              if (weak_alive.lock()) {  // not destroyed since the job ended
                finished(result);
              }
            });
        }
      });
  }

  void finished(const Result & result)
  {
    Done done = std::move(entries_.front().done);
    entries_.pop_front();
    running_ = false;
    done(result);
    start_next();
  }

  ExecutorQueue::SharedPtr queue_;
  OnException on_exception_;
  std::deque<Entry> entries_;  // oldest first; the front one is on the worker if running_
  bool running_ = false;
  std::thread worker_;
  std::atomic<bool> cancel_{false};
  std::shared_ptr<void> alive_ = std::make_shared<char>();  // expires with the worker
};

}  // namespace common
}  // namespace aws_iot_bridge

#endif  // AWS_IOT_BRIDGE__COMMON__SERIAL_WORKER_HPP_
