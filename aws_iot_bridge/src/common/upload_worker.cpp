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

#include "aws_iot_bridge/common/upload_worker.hpp"

#include <string>
#include <utility>

namespace aws_iot_bridge
{
namespace common
{

UploadWorker::UploadWorker(ExecutorQueue::SharedPtr queue)
: SerialWorker<HttpPutResult>(
    std::move(queue), [](const std::string & what) {
      HttpPutResult result;
      result.error = "upload failed: " + what;
      return result;
    })
{
}

}  // namespace common
}  // namespace aws_iot_bridge
