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

#include "aws_iot_bridge/common/s3_presigned_url.hpp"

#include <algorithm>
#include <cctype>
#include <regex>
#include <string>

namespace aws_iot_bridge
{
namespace common
{

namespace
{
std::string lower(std::string s)
{
  std::transform(
    s.begin(), s.end(), s.begin(), [](unsigned char c) {return std::tolower(c);});
  return s;
}

bool ends_with(const std::string & s, const std::string & suffix)
{
  return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(),
          suffix) == 0;
}

// What is left of an S3 host once ".amazonaws.com" (or ".amazonaws.com.cn") is
// taken off: an optional bucket (or, for an access point, name-account), then
// the S3 service label(s). Only endpoints that take PutObject: not s3-website,
// s3-control or s3tables.
bool is_s3_host_prefix(const std::string & rest)
{
  static const std::string region = "[a-z]{2}(?:-[a-z]+)+-[0-9]+";
  static const std::regex pattern(
    "^(?:"
    // virtual-hosted (a bucket) or path-style (none):
    "(?:[a-z0-9][a-z0-9.-]*\\.)?"
    "(?:s3|s3-" + region + "|s3\\." + region + "|s3\\.dualstack\\." + region +
    "|s3-fips\\." + region + "|s3-fips\\.dualstack\\." + region +
    "|s3-accelerate|s3-accelerate\\.dualstack)"
    "|"
    // an access point:
    "[a-z0-9][a-z0-9-]*-[0-9]{12}\\.s3-accesspoint(?:-fips)?\\.(?:dualstack\\.)?" + region +
    ")$");
  return std::regex_match(rest, pattern);
}

// True if \p query has parameter \p name (given in lower case, matched without
// case) with a non-empty value.
bool has_query_parameter(const std::string & query, const std::string & name)
{
  size_t start = 0;
  while (start <= query.size()) {
    const size_t end = std::min(query.find('&', start), query.size());
    const std::string pair = query.substr(start, end - start);
    const size_t equals = pair.find('=');
    if (equals != std::string::npos && equals + 1 < pair.size() &&
      lower(pair.substr(0, equals)) == name)
    {
      return true;
    }
    start = end + 1;
  }
  return false;
}
}  // namespace

std::string check_s3_presigned_url(const std::string & url)
{
  if (std::any_of(
      url.begin(), url.end(), [](unsigned char c) {return c <= 0x20 || c >= 0x7f || c == '\\';}))
  {
    return "the URL contains a space, control, backslash or non-ASCII character";
  }
  static const std::string scheme = "https://";
  if (lower(url.substr(0, scheme.size())) != scheme) {
    return "the URL must start with https://";
  }
  const size_t authority_end = url.find_first_of("/?#", scheme.size());
  const std::string authority = url.substr(
    scheme.size(), authority_end == std::string::npos ? std::string::npos :
    authority_end - scheme.size());
  if (authority.find('@') != std::string::npos) {
    return "the URL must not contain user information";
  }
  std::string host = lower(authority);
  const size_t colon = host.find(':');
  if (colon != std::string::npos) {
    if (host.substr(colon) != ":443") {
      return "the URL must use port 443";
    }
    host.erase(colon);
  }
  std::string rest;
  for (const char * suffix : {".amazonaws.com.cn", ".amazonaws.com"}) {
    if (ends_with(host, suffix)) {
      rest = host.substr(0, host.size() - std::string(suffix).size());
      break;
    }
  }
  if (rest.empty() || !is_s3_host_prefix(rest)) {
    return "the URL's host is not an Amazon S3 endpoint";
  }

  const size_t query_start = url.find('?');
  std::string query;
  if (query_start != std::string::npos) {
    const size_t fragment = url.find('#', query_start);
    query = url.substr(
      query_start + 1, fragment == std::string::npos ? std::string::npos :
      fragment - query_start - 1);
  }
  const bool v4 = has_query_parameter(query, "x-amz-signature");
  const bool v2 = has_query_parameter(query, "signature") &&
    has_query_parameter(query, "awsaccesskeyid") && has_query_parameter(query, "expires");
  if (!v4 && !v2) {
    return "the URL is not presigned (it has no signature in its query)";
  }
  return "";
}

}  // namespace common
}  // namespace aws_iot_bridge
