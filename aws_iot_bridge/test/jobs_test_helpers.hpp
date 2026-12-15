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

#ifndef JOBS_TEST_HELPERS_HPP_
#define JOBS_TEST_HELPERS_HPP_

#include <gtest/gtest.h>

#include <string>

#include "aws_iot_bridge/common/json_util.hpp"
#include "json/json.h"

namespace jobs_test
{
// Topics and payloads of thing robot-7's Jobs, as AWS IoT uses them.
constexpr const char * kNotify = "$aws/things/robot-7/jobs/notify-next";
constexpr const char * kNextGet = "$aws/things/robot-7/jobs/$next/get";
constexpr const char * kNextAccepted = "$aws/things/robot-7/jobs/$next/get/accepted";
constexpr const char * kNextRejected = "$aws/things/robot-7/jobs/$next/get/rejected";

inline std::string update_topic(const std::string & job_id, const std::string & suffix = "")
{
  return "$aws/things/robot-7/jobs/" + job_id + "/update" + suffix;
}

// A next-execution reply or notify-next payload.
inline std::string execution(
  const std::string & job_id, int version,
  const std::string & document = R"({"ros_action":"/fibonacci"})")
{
  return R"({"execution":{"jobId":")" + job_id + R"(","status":"QUEUED","versionNumber":)" +
         std::to_string(version) + R"(,"jobDocument":)" + document + "}}";
}

inline Json::Value parse(const std::string & json)
{
  Json::Value doc;
  std::string error;
  EXPECT_TRUE(aws_iot_bridge::common::parse_json(json, doc, error)) << json;
  return doc;
}
}  // namespace jobs_test

#endif  // JOBS_TEST_HELPERS_HPP_
