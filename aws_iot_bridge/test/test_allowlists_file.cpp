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

// read_allowlist() and load_allowlist(): a bridge's section of the allowlists
// file.

#include <gtest/gtest.h>
#include <unistd.h>

#include <cstdio>
#include <fstream>
#include <string>

#include "aws_iot_bridge/common/allowlists_file.hpp"
#include "aws_iot_bridge/common/json_util.hpp"
#include "json/json.h"
#include "log_capture.hpp"
#include "rclcpp/logger.hpp"

using aws_iot_bridge::common::dump_json;
using aws_iot_bridge::common::load_allowlist;
using aws_iot_bridge::common::read_allowlist;

namespace
{
// A temporary allowlists file, removed when it goes out of scope.
struct TempFile
{
  std::string path;
  explicit TempFile(const std::string & contents, const std::string & tag = "")
  : path("/tmp/aws_iot_bridge_allowlists_" + tag + std::to_string(::getpid()) + ".json")
  {
    std::ofstream(path) << contents;
  }
  ~TempFile() {std::remove(path.c_str());}
};

rclcpp::Logger logger() {return rclcpp::get_logger("allowlists_file_test");}
}  // namespace

TEST(AllowlistsFileTest, TheSectionsAllowlistIsRead)
{
  TempFile file(R"({"things":{"allowlist":[{"name":"a"}]},"others":{"allowlist":[{"x":1}]}})");
  std::string error = "stale";
  EXPECT_EQ(dump_json(read_allowlist(file.path, "things", &error)), R"([{"name":"a"}])");
  EXPECT_TRUE(error.empty()) << error;
}

// A file that cannot be had is an empty allowlist, with an error. A file
// without the bridge's section is an empty one, without error.
TEST(AllowlistsFileTest, AFileThatCannotBeReadIsAnEmptyAllowlist)
{
  std::string error;
  EXPECT_TRUE(read_allowlist("/no/such/a.json", "things", &error).empty());
  EXPECT_EQ(error, "could not open allowlists_file /no/such/a.json");
  {
    TempFile file("not json", "a");
    EXPECT_TRUE(read_allowlist(file.path, "things", &error).empty());
    EXPECT_NE(error.find("is not a JSON object"), std::string::npos) << error;
  }
  {
    TempFile file("[1]", "e");
    EXPECT_TRUE(read_allowlist(file.path, "things", &error).empty());
    EXPECT_NE(error.find("is not a JSON object"), std::string::npos) << error;
  }
  {
    TempFile file(R"({"things":{"allowlist":{}}})", "b");
    EXPECT_TRUE(read_allowlist(file.path, "things", &error).empty());
    EXPECT_NE(error.find("\"things\" has no \"allowlist\" array"), std::string::npos) << error;
  }
  {
    TempFile file(R"({"things":"x"})", "c");
    EXPECT_TRUE(read_allowlist(file.path, "things", &error).empty());
    EXPECT_FALSE(error.empty());
  }
  {
    TempFile file(R"({"others":{"allowlist":[1]}})", "d");
    const Json::Value allowlist = read_allowlist(file.path, "things", &error);
    EXPECT_TRUE(allowlist.isArray());
    EXPECT_TRUE(allowlist.empty());
    EXPECT_TRUE(error.empty()) << error;
  }
}

TEST(AllowlistsFileTest, LoadLogsTheNumberOfEntries)
{
  TempFile file(R"({"things":{"allowlist":[{"name":"a"},{"name":"b"}]}})");
  log_capture::LogCapture logs;
  const Json::Value allowlist = load_allowlist(logger(), file.path, "things");
  EXPECT_EQ(allowlist.size(), 2u);
  EXPECT_EQ(logs.count("INFO", "allowlists_file " + file.path + ": 2 things entries"), 1u);
}

TEST(AllowlistsFileTest, WithoutAFileTheAllowlistIsEmpty)
{
  log_capture::LogCapture logs;
  const Json::Value allowlist = load_allowlist(logger(), "", "things");
  EXPECT_TRUE(allowlist.isArray());
  EXPECT_TRUE(allowlist.empty());
  EXPECT_EQ(logs.count("INFO", "no allowlists_file: the things allowlist is empty"), 1u);
}

TEST(AllowlistsFileTest, AnUnreadableFileIsLoggedAsAnErrorAndIsEmpty)
{
  log_capture::LogCapture logs;
  const Json::Value allowlist = load_allowlist(logger(), "/no/such/a.json", "things");
  EXPECT_TRUE(allowlist.isArray());
  EXPECT_TRUE(allowlist.empty());
  EXPECT_EQ(
    logs.count(
      "ERROR", "could not open allowlists_file /no/such/a.json; the things allowlist is empty"),
    1u);
}
