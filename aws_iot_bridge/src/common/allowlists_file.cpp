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

#include "aws_iot_bridge/common/allowlists_file.hpp"

#include <fstream>
#include <sstream>
#include <filesystem>
#include <string>
#include <vector>

#include "aws_iot_bridge/common/json_util.hpp"
#include "rclcpp/logging.hpp"

namespace aws_iot_bridge
{
namespace common
{

namespace
{
// The allowlists file at \p path as a JSON object; null with \p error set if it
// cannot be read or is not one.
Json::Value read_file(const std::string & path, std::string * error)
{
  std::ifstream f(path);
  if (!f) {
    *error = "could not open allowlists_file " + path;
    return Json::Value();
  }
  std::stringstream ss;
  ss << f.rdbuf();
  Json::Value doc;
  std::string parse_error;
  if (!parse_json(ss.str(), doc, parse_error) || !doc.isObject()) {
    *error = "allowlists_file " + path + " is not a JSON object" +
      (parse_error.empty() ? "" : ": " + parse_error);
    return Json::Value();
  }
  return doc;
}
}  // namespace

Json::Value read_allowlist(
  const std::string & path, const std::string & section, std::string * error)
{
  error->clear();
  const Json::Value doc = read_file(path, error);
  if (!error->empty() || !doc.isMember(section)) {
    return Json::Value(Json::arrayValue);  // a file without the section: an empty allowlist
  }
  if (!doc[section].isObject() || !doc[section]["allowlist"].isArray()) {
    *error = "allowlists_file " + path + ": \"" + section + "\" has no \"allowlist\" array";
    return Json::Value(Json::arrayValue);
  }
  return doc[section]["allowlist"];
}

Json::Value load_allowlist(
  const rclcpp::Logger & logger, const std::string & path, const std::string & section)
{
  if (path.empty()) {
    RCLCPP_INFO(logger, "no allowlists_file: the %s allowlist is empty", section.c_str());
    return Json::Value(Json::arrayValue);
  }
  std::string error;
  Json::Value allowlist = read_allowlist(path, section, &error);
  if (!error.empty()) {
    RCLCPP_ERROR(logger, "%s; the %s allowlist is empty", error.c_str(), section.c_str());
  } else {
    RCLCPP_INFO(
      logger, "allowlists_file %s: %u %s entries", path.c_str(), allowlist.size(),
      section.c_str());
  }
  return allowlist;
}

std::vector<std::string> read_bag_directories(
  const std::string & allowlists_file, std::string * error)
{
  error->clear();
  const Json::Value doc = read_file(allowlists_file, error);
  if (!error->empty()) {
    return {};
  }
  if (!doc.isMember("rosbag_uploader")) {
    return {};
  }
  const Json::Value & section = doc["rosbag_uploader"];
  const std::string where = "allowlists_file " + allowlists_file + ": \"rosbag_uploader\" ";
  if (!section.isObject() || !section["bag_directories"].isArray()) {
    *error = where + "has no \"bag_directories\" array";
    return {};
  }
  const std::string unexpected = unexpected_key(section, {"bag_directories"});
  if (!unexpected.empty()) {
    *error = where + "has an unexpected key \"" + unexpected + "\"";
    return {};
  }
  std::vector<std::string> directories;
  for (const Json::Value & entry : section["bag_directories"]) {
    if (!entry.isString() || !std::filesystem::path(entry.asString()).is_absolute()) {
      *error = where + "\"bag_directories\" must be absolute paths";
      return {};
    }
    directories.push_back(entry.asString());
  }
  return directories;
}

}  // namespace common
}  // namespace aws_iot_bridge
