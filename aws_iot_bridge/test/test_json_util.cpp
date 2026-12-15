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

#include <gtest/gtest.h>

#include <string>

#include "aws_iot_bridge/common/json_util.hpp"

using aws_iot_bridge::common::dump_json;
using aws_iot_bridge::common::parse_json;

TEST(JsonUtil, ParseValidJson)
{
  Json::Value out;
  std::string err;
  EXPECT_TRUE(parse_json(R"({"a":1,"b":[2,3]})", out, err));
  EXPECT_EQ(out["a"].asInt(), 1);
  EXPECT_EQ(out["b"][1].asInt(), 3);
  EXPECT_TRUE(err.empty());
}

TEST(JsonUtil, ParseInvalidJsonReportsError)
{
  Json::Value out;
  std::string err;
  EXPECT_FALSE(parse_json("{not valid", out, err));
  EXPECT_FALSE(err.empty());
}

TEST(JsonUtil, DumpJsonIsCompact)
{
  Json::Value v;
  v["k"] = "val";
  const std::string s = dump_json(v);
  EXPECT_EQ(s.find('\n'), std::string::npos) << "dump should be compact";
  EXPECT_NE(s.find("\"k\""), std::string::npos);
}

namespace
{
Json::Value parsed(const std::string & text)
{
  Json::Value v;
  std::string err;
  EXPECT_TRUE(aws_iot_bridge::common::parse_json(text, v, err)) << err;
  return v;
}
}  // namespace

TEST(JsonUtil, UnexpectedKeyIsTheFirstMemberNotExpected)
{
  using aws_iot_bridge::common::unexpected_key;
  EXPECT_EQ(unexpected_key(parsed(R"({"a":1,"b":2})"), {"a", "b", "c"}), "");
  EXPECT_EQ(unexpected_key(parsed("{}"), {"a"}), "");
  EXPECT_EQ(unexpected_key(parsed(R"({"a":1,"z":2,"y":3})"), {"a"}), "y");
}
