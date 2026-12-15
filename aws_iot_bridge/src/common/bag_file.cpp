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

#include "aws_iot_bridge/common/bag_file.hpp"

#include <sys/stat.h>

#include <algorithm>
#include <cstddef>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <system_error>
#include <utility>
#include <vector>


namespace aws_iot_bridge
{
namespace common
{

namespace
{
// \p seconds since the epoch as UTC ISO 8601, like 2026-11-19T14:15:51Z.
std::string iso8601_utc(std::time_t seconds)
{
  std::tm utc {};
  char text[32] = {};
  if (::gmtime_r(&seconds, &utc) == nullptr ||
    std::strftime(text, sizeof(text), "%Y-%m-%dT%H:%M:%SZ", &utc) == 0)
  {
    return "";
  }
  return text;
}

bool ends_with(const std::string & s, const std::string & suffix)
{
  return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(),
          suffix) == 0;
}

bool starts_with(const std::string & s, const std::string & prefix)
{
  return s.compare(0, prefix.size(), prefix) == 0;
}

// True if the real path \p real is below one of \p directories, compared by
// path components (so /data/bags2/a.mcap is not in /data/bags).
bool in_a_directory(
  const std::filesystem::path & real, const std::vector<std::string> & directories)
{
  for (const std::string & directory : directories) {
    std::error_code ec;
    const std::filesystem::path base = std::filesystem::canonical(directory, ec);
    if (ec) {
      continue;
    }
    const std::filesystem::path rel = real.lexically_relative(base);
    if (!rel.empty() && rel != "." && *rel.begin() != "..") {
      return true;
    }
  }
  return false;
}
}  // namespace

std::string resolve_bag_file(
  const std::string & path, const std::vector<std::string> & bag_directories,
  std::string & resolved, std::int64_t & size, bool & not_a_bag)
{
  not_a_bag = false;
  std::error_code ec;
  const std::filesystem::path real = std::filesystem::canonical(path, ec);
  if (ec) {
    return "cannot open bag file: " + path;
  }
  if (!in_a_directory(real, bag_directories)) {
    not_a_bag = true;
    return path + " is not in the rosbag uploader's bag_directories";
  }
  if (!std::filesystem::is_regular_file(real, ec) || ec) {
    not_a_bag = true;
    return path + " is not a rosbag2 bag file (not a regular file)";
  }
  const std::string name = real.filename().string();
  const bool compressed = ends_with(name, ".zstd");
  const std::string stem = compressed ? name.substr(0, name.size() - 5) : name;
  const bool mcap = ends_with(stem, ".mcap");
  if (!mcap && !ends_with(stem, ".db3")) {
    not_a_bag = true;
    return path + " is not a rosbag2 bag file (expected .mcap or .db3, optionally .zstd)";
  }

  std::ifstream file(real, std::ios::binary);
  if (!file) {
    return "cannot open bag file: " + path;
  }
  char head[16] = {};
  file.read(head, sizeof(head));  // a file shorter than that just has a short start
  const std::string start(head, static_cast<size_t>(file.gcount()));
  // The signature of the format: zstd frame, MCAP magic, SQLite header.
  const bool signature = compressed ?
    starts_with(start, std::string("\x28\xb5\x2f\xfd", 4)) :
    mcap ? starts_with(start, std::string("\x89MCAP0\r\n", 8)) :
    starts_with(start, std::string("SQLite format 3\0", 16));
  if (!signature) {
    not_a_bag = true;
    return path + " is not a rosbag2 bag file (it does not start like one)";
  }

  const auto bytes = std::filesystem::file_size(real, ec);
  if (ec) {
    return "cannot open bag file: " + path;
  }
  resolved = real.string();
  size = static_cast<std::int64_t>(bytes);
  return "";
}

BagListing list_bag_files(
  const std::vector<std::string> & bag_directories, std::size_t cap,
  const std::atomic<bool> * cancel)
{
  struct Found
  {
    ListedBag bag;
    struct timespec mtime;
  };
  std::vector<Found> found;
  std::set<std::string> seen;  // real paths
  bool truncated = false;
  const auto cancelled = [cancel]() {return cancel != nullptr && cancel->load();};
  for (const std::string & directory : bag_directories) {
    if (truncated || cancelled()) {
      break;
    }
    std::error_code ec;
    // Without follow_directory_symlink: a link to a directory is not entered.
    std::filesystem::recursive_directory_iterator it(
      directory, std::filesystem::directory_options::skip_permission_denied, ec);
    // An error moving on (other than a directory it may not read) ends this
    // directory's walk.
    for (; !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
      if (cancelled()) {
        break;
      }
      std::error_code type_ec;
      const auto type = it->symlink_status(type_ec).type();
      if (type_ec || type == std::filesystem::file_type::directory) {
        continue;
      }
      const std::string path = it->path().string();
      std::string resolved;
      std::int64_t size = 0;
      bool not_a_bag = false;
      if (!resolve_bag_file(path, bag_directories, resolved, size, not_a_bag).empty() ||
        seen.count(resolved) != 0)
      {
        continue;
      }
      struct stat st {};
      if (::stat(resolved.c_str(), &st) != 0) {
        continue;
      }
      if (found.size() >= cap) {
        truncated = true;
        break;
      }
      seen.insert(resolved);
      found.push_back(Found{ListedBag{path, size, iso8601_utc(st.st_mtim.tv_sec)}, st.st_mtim});
    }
  }
  std::sort(
    found.begin(), found.end(), [](const Found & a, const Found & b) {
      if (a.mtime.tv_sec != b.mtime.tv_sec) {
        return a.mtime.tv_sec > b.mtime.tv_sec;
      }
      if (a.mtime.tv_nsec != b.mtime.tv_nsec) {
        return a.mtime.tv_nsec > b.mtime.tv_nsec;
      }
      return a.bag.bag_path < b.bag.bag_path;
    });
  BagListing listing;
  listing.truncated = truncated;
  listing.bags.reserve(found.size());
  for (Found & f : found) {
    listing.bags.push_back(std::move(f.bag));
  }
  return listing;
}

}  // namespace common
}  // namespace aws_iot_bridge
