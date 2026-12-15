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

#ifndef CONFIG_TEST_HELPERS_HPP_
#define CONFIG_TEST_HELPERS_HPP_

#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <fstream>
#include <string>

#include "rclcpp/node_options.hpp"
#include "rclcpp/parameter.hpp"

namespace config_test
{
/// Node options that give a bridge an allowlists file whose \p section holds
/// \p section_json (e.g. `{"allowlist":[...]}`). The file is written under /tmp
/// with a name of its own, and removed when the test process exits.
inline rclcpp::NodeOptions allowlists(
  const std::string & section, const std::string & section_json)
{
  static std::atomic<int> counter{0};
  struct Files
  {
    std::string prefix = "/tmp/aws_iot_bridge_test_allowlists_" + std::to_string(::getpid());
    int count = 0;
    ~Files()
    {
      for (int i = 0; i < count; ++i) {
        std::remove((prefix + "_" + std::to_string(i) + ".json").c_str());
      }
    }
  };
  static Files files;
  const int n = counter++;
  files.count = n + 1;
  const std::string path = files.prefix + "_" + std::to_string(n) + ".json";
  std::ofstream(path) << "{\"" << section << "\":" << section_json << "}";
  return rclcpp::NodeOptions().parameter_overrides({{"allowlists_file", path}});
}
}  // namespace config_test

#endif  // CONFIG_TEST_HELPERS_HPP_
