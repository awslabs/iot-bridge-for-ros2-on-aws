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

#ifndef AWS_IOT_BRIDGE__COMMON__ALLOWLISTS_FILE_HPP_
#define AWS_IOT_BRIDGE__COMMON__ALLOWLISTS_FILE_HPP_

#include <string>
#include <vector>

#include "json/json.h"
#include "rclcpp/logger.hpp"

namespace aws_iot_bridge
{
namespace common
{

/// The allowlists file holds one section per bridge, each with its allowlist:
/// `{"<section>": {"allowlist": [entries...]}, ...}`, and one for the rosbag
/// uploader: `{"rosbag_uploader": {"bag_directories": [paths...]}}`.
///
/// read_allowlist() returns the `allowlist` array of \p section in the file
/// \p path. If the file cannot be read, is not a JSON object, or its section is
/// not an object with an `allowlist` array, it returns an empty array and sets
/// \p error; a file without the section gives an empty array and no error.
Json::Value read_allowlist(
  const std::string & path, const std::string & section, std::string * error);

/// A bridge's allowlist, read at start: read_allowlist(), logged to \p logger.
/// An empty \p path (no file) or a file that cannot be had (an error) gives an
/// empty array.
Json::Value load_allowlist(
  const rclcpp::Logger & logger, const std::string & path, const std::string & section);

/// Reads the rosbag uploader's `bag_directories` from the allowlists file at
/// \p allowlists_file: its `rosbag_uploader` section, an object with one key,
/// `bag_directories`, an array of absolute paths. A file without the section
/// gives none. \returns them, or none with \p error set if the file cannot be
/// read or the section is not like that.
std::vector<std::string> read_bag_directories(
  const std::string & allowlists_file, std::string * error);

}  // namespace common
}  // namespace aws_iot_bridge

#endif  // AWS_IOT_BRIDGE__COMMON__ALLOWLISTS_FILE_HPP_
