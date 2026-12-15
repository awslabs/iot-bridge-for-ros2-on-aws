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

#ifndef LOG_CAPTURE_HPP_
#define LOG_CAPTURE_HPP_

#include <cstdarg>
#include <cstdio>
#include <mutex>
#include <string>
#include <vector>

#include "rcutils/error_handling.h"
#include "rcutils/logging.h"

namespace log_capture
{

/// While it exists, records every ROS log line (any logger) as
/// "<SEVERITY> <message>", and still prints it. One at a time.
class LogCapture
{
public:
  LogCapture()
  {
    // Initialized now, so that a later first log line does not reset the handler.
    if (rcutils_logging_initialize() != RCUTILS_RET_OK) {
      rcutils_reset_error();
    }
    std::lock_guard<std::mutex> lock(mutex());
    previous() = rcutils_logging_get_output_handler();
    lines().clear();
    rcutils_logging_set_output_handler(&LogCapture::handle);
  }
  ~LogCapture()
  {
    std::lock_guard<std::mutex> lock(mutex());
    rcutils_logging_set_output_handler(previous());
  }
  LogCapture(const LogCapture &) = delete;
  LogCapture & operator=(const LogCapture &) = delete;

  /// The lines recorded so far.
  std::vector<std::string> recorded() const
  {
    std::lock_guard<std::mutex> lock(mutex());
    return lines();
  }

  /// The number of lines of \p severity ("WARN", ...) that contain \p text.
  size_t count(const std::string & severity, const std::string & text) const
  {
    size_t n = 0;
    for (const auto & line : recorded()) {
      n += line.rfind(severity + " ", 0) == 0 && line.find(text) != std::string::npos;
    }
    return n;
  }

private:
  static void handle(
    const rcutils_log_location_t * location, int severity, const char * name,
    rcutils_time_point_value_t timestamp, const char * format, va_list * args)
  {
    va_list copy;
    va_copy(copy, *args);
    char buffer[2048];
    vsnprintf(buffer, sizeof(buffer), format, copy);
    va_end(copy);
    const char * label = severity >= RCUTILS_LOG_SEVERITY_FATAL ? "FATAL" :
      severity >= RCUTILS_LOG_SEVERITY_ERROR ? "ERROR" :
      severity >= RCUTILS_LOG_SEVERITY_WARN ? "WARN" :
      severity >= RCUTILS_LOG_SEVERITY_INFO ? "INFO" : "DEBUG";
    {
      std::lock_guard<std::mutex> lock(mutex());
      lines().push_back(std::string(label) + " " + buffer);
    }
    if (previous() != nullptr) {
      previous()(location, severity, name, timestamp, format, args);
    }
  }

  static std::mutex & mutex()
  {
    static std::mutex m;
    return m;
  }
  static std::vector<std::string> & lines()
  {
    static std::vector<std::string> l;
    return l;
  }
  static rcutils_logging_output_handler_t & previous()
  {
    static rcutils_logging_output_handler_t p = nullptr;
    return p;
  }
};

}  // namespace log_capture

#endif  // LOG_CAPTURE_HPP_
