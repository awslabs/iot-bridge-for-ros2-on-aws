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

#ifndef AWS_IOT_BRIDGE__COMMON__BAG_FILE_HPP_
#define AWS_IOT_BRIDGE__COMMON__BAG_FILE_HPP_

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace aws_iot_bridge
{
namespace common
{

/// Checks that \p path names a rosbag2 bag file in one of \p bag_directories
/// that can be read, for the one thing a Command may do with a file: upload it
/// (and, if asked, remove it). Anything else on the robot (keys, configuration,
/// other applications' files, bags elsewhere) is refused. The file's real path,
/// once symbolic links and `..` are followed (that real path is what the checks
/// and \p resolved are about), must be inside the real path of one of
/// \p bag_directories (at any depth), and the file must be a regular file with
/// the name of a rosbag2 storage file (`.mcap` or `.db3`, each optionally
/// `.zstd` compressed) that starts with that format's signature.
///
/// A recorder writes the bag's `metadata.yaml` only when it closes, so a bag
/// file is judged by itself, not by that file.
///
/// \param bag_directories absolute paths; one that does not exist matches
///   nothing
/// \param resolved the real path of the file
/// \param size its size in bytes
/// \param not_a_bag set if the reason is that it is not an allowed bag file
///   rather than that it could not be read
/// \returns "" if it is an allowed bag file, else why not.
std::string resolve_bag_file(
  const std::string & path, const std::vector<std::string> & bag_directories,
  std::string & resolved, std::int64_t & size, bool & not_a_bag);

/// The most bags list_bag_files() is asked to collect by the rosbag uploader.
constexpr std::size_t kMaxListedBags = 2000;

/// A bag file found by list_bag_files().
struct ListedBag
{
  std::string bag_path;  ///< the path as found below a bag directory
  std::int64_t bytes = 0;
  std::string modified;  ///< last modification, UTC ISO 8601 (2026-11-19T14:15:51Z)
};

/// What list_bag_files() found.
struct BagListing
{
  std::vector<ListedBag> bags;  ///< newest first (by modification time, then path)
  bool truncated = false;  ///< there were more bags than the cap
  std::string error;  ///< set by the caller if the walk could not be made
};

/// Every file at any depth below each of \p bag_directories that
/// resolve_bag_file() accepts, so each one listed can be uploaded by the path
/// given. The walk does not follow symbolic links to directories; a symbolic
/// link to a file is listed if its target is accepted. A directory that does
/// not exist or cannot be read is skipped. A file found under two of the
/// directories (one inside the other), or by two paths, is listed once, by the
/// first path found. At most \p cap bags are collected: on finding one more the
/// walk stops and `truncated` is set, so which bags a truncated listing holds
/// depends on the order of the walk, not on their age. The walk stops early,
/// with what it has, once \p cancel (if given) is true.
BagListing list_bag_files(
  const std::vector<std::string> & bag_directories, std::size_t cap,
  const std::atomic<bool> * cancel = nullptr);

}  // namespace common
}  // namespace aws_iot_bridge

#endif  // AWS_IOT_BRIDGE__COMMON__BAG_FILE_HPP_
