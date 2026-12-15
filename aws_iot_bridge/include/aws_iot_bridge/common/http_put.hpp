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

#ifndef AWS_IOT_BRIDGE__COMMON__HTTP_PUT_HPP_
#define AWS_IOT_BRIDGE__COMMON__HTTP_PUT_HPP_

#include <atomic>
#include <cstdint>
#include <string>

namespace aws_iot_bridge
{
namespace common
{

/// Result of a presigned-URL HTTP PUT.
struct HttpPutResult
{
  bool ok = false;
  int64_t http_status = 0;
  std::string error;  ///< non-empty on local/transport failure
};

/// The one upload mechanism shared by the services bridge (large service
/// responses) and the rosbag uploader: a single HTTP PUT to a presigned S3 URL,
/// no multipart, no credential provider (the URL carries the auth). Works
/// identically standalone and under Greengrass since it is plain HTTPS.
///
/// Both calls block until the transfer ends, so run them off the executor thread
/// when the body is large. A connection must be established within 30 s, and
/// the transfer is abandoned if it moves fewer than 1 KiB/s for 60 s; there is
/// no limit on the total time, which slow links legitimately need.
/// Thread-safe: they may run on several threads at once.

/// Upload \p body to \p url, with \p content_type as the Content-Type header.
/// Setting \p cancel to true from another thread aborts the transfer within
/// about a second.
HttpPutResult http_put(
  const std::string & url,
  const std::string & body,
  const std::string & content_type,
  const std::atomic<bool> * cancel = nullptr);

/// Upload the file at \p path to \p url, streamed from disk (memory use does not
/// grow with the file). \p cancel works as for http_put().
HttpPutResult http_put_file(
  const std::string & url,
  const std::string & path,
  const std::string & content_type,
  const std::atomic<bool> * cancel = nullptr);

}  // namespace common
}  // namespace aws_iot_bridge

#endif  // AWS_IOT_BRIDGE__COMMON__HTTP_PUT_HPP_
