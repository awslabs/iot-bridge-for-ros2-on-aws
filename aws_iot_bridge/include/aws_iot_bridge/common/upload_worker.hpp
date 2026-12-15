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

#ifndef AWS_IOT_BRIDGE__COMMON__UPLOAD_WORKER_HPP_
#define AWS_IOT_BRIDGE__COMMON__UPLOAD_WORKER_HPP_

#include "aws_iot_bridge/common/executor_queue.hpp"
#include "aws_iot_bridge/common/http_put.hpp"
#include "aws_iot_bridge/common/serial_worker.hpp"

namespace aws_iot_bridge
{
namespace common
{

/// Runs uploads one at a time on a worker thread, in the order submitted, so a
/// slow upload never holds the executor thread that every node in the process
/// shares. When an upload ends, its result is handed back to the executor
/// through the node's ExecutorQueue, where the caller's `done` runs.
///
/// submit() and the `done` callbacks run on the executor thread; `job` runs on
/// the worker thread and must give up promptly once `cancel` is true. A job that
/// throws fails its upload (`error` "upload failed: <why>"). Destroying the
/// worker cancels the upload in progress and drops the queued ones without
/// calling their `done`.
class UploadWorker : public SerialWorker<HttpPutResult>
{
public:
  explicit UploadWorker(ExecutorQueue::SharedPtr queue);
};

}  // namespace common
}  // namespace aws_iot_bridge

#endif  // AWS_IOT_BRIDGE__COMMON__UPLOAD_WORKER_HPP_
