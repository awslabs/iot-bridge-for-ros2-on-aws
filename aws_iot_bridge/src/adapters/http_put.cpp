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

#include "aws_iot_bridge/common/http_put.hpp"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <fstream>
#include <mutex>
#include <string>

#include "curl/curl.h"

namespace aws_iot_bridge
{
namespace common
{

namespace
{
constexpr long kConnectTimeoutSec = 30;  // NOLINT(runtime/int): libcurl takes long
constexpr long kLowSpeedBytesPerSec = 1024;  // NOLINT(runtime/int)
constexpr long kLowSpeedTimeSec = 60;  // NOLINT(runtime/int)

// libcurl's implicit initialisation is only thread-safe in some builds:
// initialise once, explicitly, before the first transfer.
void init_curl_once()
{
  static std::once_flag once;
  std::call_once(once, []() {curl_global_init(CURL_GLOBAL_DEFAULT);});
}

struct BodyReader
{
  const std::string * body;
  size_t offset;
};

size_t read_body(char * buffer, size_t size, size_t nitems, void * userdata)
{
  auto * st = static_cast<BodyReader *>(userdata);
  const size_t want = size * nitems;
  const size_t remaining = st->body->size() - st->offset;
  const size_t n = remaining < want ? remaining : want;
  if (n > 0) {
    std::char_traits<char>::copy(buffer, st->body->data() + st->offset, n);
    st->offset += n;
  }
  return n;
}

size_t read_file(char * buffer, size_t size, size_t nitems, void * userdata)
{
  auto * in = static_cast<std::ifstream *>(userdata);
  in->read(buffer, static_cast<std::streamsize>(size * nitems));
  if (in->bad()) {
    return CURL_READFUNC_ABORT;
  }
  return static_cast<size_t>(in->gcount());
}

int check_cancel(void * userdata, curl_off_t, curl_off_t, curl_off_t, curl_off_t)
{
  const auto * cancel = static_cast<const std::atomic<bool> *>(userdata);
  return (cancel != nullptr && cancel->load()) ? 1 : 0;  // non-zero aborts
}

size_t discard_write(char *, size_t size, size_t nmemb, void *)
{
  return size * nmemb;  // ignore any S3 response body
}

HttpPutResult put(
  const std::string & url, const std::string & content_type, curl_off_t size,
  curl_read_callback reader, void * reader_data, const std::atomic<bool> * cancel)
{
  HttpPutResult result;
  init_curl_once();
  CURL * curl = curl_easy_init();
  if (!curl) {
    result.error = "curl_easy_init failed";
    return result;
  }
  struct curl_slist * headers = nullptr;
  headers = curl_slist_append(headers, ("Content-Type: " + content_type).c_str());

  curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
  curl_easy_setopt(curl, CURLOPT_UPLOAD, 1L);  // a PUT of the read data
  curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
  curl_easy_setopt(curl, CURLOPT_READFUNCTION, reader);
  curl_easy_setopt(curl, CURLOPT_READDATA, reader_data);
  curl_easy_setopt(curl, CURLOPT_INFILESIZE_LARGE, size);
  curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, discard_write);
  curl_easy_setopt(curl, CURLOPT_FAILONERROR, 0L);  // we read the status ourselves
  curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, kConnectTimeoutSec);
  curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, kLowSpeedBytesPerSec);
  curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, kLowSpeedTimeSec);
  if (cancel != nullptr) {
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, check_cancel);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, cancel);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
  }

  const CURLcode rc = curl_easy_perform(curl);
  if (rc == CURLE_ABORTED_BY_CALLBACK) {
    result.error = "upload cancelled";
  } else if (rc != CURLE_OK) {
    result.error = curl_easy_strerror(rc);
  } else {
    int64_t code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
    result.http_status = code;
    result.ok = (code >= 200 && code < 300);
    if (!result.ok) {
      result.error = "S3 PUT returned HTTP " + std::to_string(code);
    }
  }

  curl_slist_free_all(headers);
  curl_easy_cleanup(curl);
  return result;
}
}  // namespace

HttpPutResult http_put(
  const std::string & url,
  const std::string & body,
  const std::string & content_type,
  const std::atomic<bool> * cancel)
{
  BodyReader reader{&body, 0};
  return put(
    url, content_type, static_cast<curl_off_t>(body.size()), read_body, &reader, cancel);
}

HttpPutResult http_put_file(
  const std::string & url,
  const std::string & path,
  const std::string & content_type,
  const std::atomic<bool> * cancel)
{
  std::ifstream in(path, std::ios::binary | std::ios::ate);
  if (!in) {
    HttpPutResult result;
    result.error = "cannot open file: " + path;
    return result;
  }
  const std::streamoff size = in.tellg();
  in.seekg(0);
  return put(url, content_type, static_cast<curl_off_t>(size), read_file, &in, cancel);
}

}  // namespace common
}  // namespace aws_iot_bridge
