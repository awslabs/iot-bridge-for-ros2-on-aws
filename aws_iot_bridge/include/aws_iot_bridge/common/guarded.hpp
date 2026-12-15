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

#ifndef AWS_IOT_BRIDGE__COMMON__GUARDED_HPP_
#define AWS_IOT_BRIDGE__COMMON__GUARDED_HPP_

#include <exception>
#include <utility>

#include "rclcpp/rclcpp.hpp"

namespace aws_iot_bridge
{
namespace common
{

/// Runs \p fn, logging (at ERROR) instead of passing on any exception it
/// throws. For callbacks that rclcpp runs on the executor: an exception leaving
/// one would end spin(), and with it every node in the process. \p what names
/// the callback in the log line.
template<typename Fn>
void guarded(const rclcpp::Logger & logger, const char * what, Fn && fn) noexcept
{
  try {
    std::forward<Fn>(fn)();
  } catch (const std::exception & e) {
    RCLCPP_ERROR(logger, "unhandled exception in %s: %s", what, e.what());
  } catch (...) {
    RCLCPP_ERROR(logger, "unhandled non-std exception in %s", what);
  }
}

}  // namespace common
}  // namespace aws_iot_bridge

#endif  // AWS_IOT_BRIDGE__COMMON__GUARDED_HPP_
