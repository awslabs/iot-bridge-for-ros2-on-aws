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

#include "aws_iot_bridge/common/json_util.hpp"

#include <initializer_list>
#include <memory>
#include <string>

namespace aws_iot_bridge
{
namespace common
{

bool parse_json(const std::string & text, Json::Value & out, std::string & error)
{
  Json::CharReaderBuilder builder;
  const std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
  const bool ok = reader->parse(text.data(), text.data() + text.size(), &out, &error);
  return ok;
}

std::string dump_json(const Json::Value & value)
{
  Json::StreamWriterBuilder builder;
  builder["indentation"] = "";  // compact
  return Json::writeString(builder, value);
}

std::string unexpected_key(
  const Json::Value & entry, std::initializer_list<const char *> expected)
{
  for (const auto & name : entry.getMemberNames()) {
    bool known = false;
    for (const char * key : expected) {
      known = known || name == key;
    }
    if (!known) {
      return name;
    }
  }
  return "";
}

}  // namespace common
}  // namespace aws_iot_bridge
