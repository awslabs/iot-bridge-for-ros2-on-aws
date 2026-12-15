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
#include <vector>

#include "aws_iot_bridge/common/s3_presigned_url.hpp"

using aws_iot_bridge::common::check_s3_presigned_url;

namespace
{
std::string query() {return "?X-Amz-Algorithm=AWS4-HMAC-SHA256&X-Amz-Signature=0123abcd";}
}  // namespace

TEST(S3PresignedUrlTest, EveryS3EndpointFormIsAccepted)
{
  const std::vector<std::string> hosts = {
    "my-bucket.s3.us-east-1.amazonaws.com",
    "my-bucket.s3.eu-central-1.amazonaws.com",
    "my.dotted.bucket.s3.us-west-2.amazonaws.com",
    "my-bucket.s3.amazonaws.com",                  // legacy global
    "my-bucket.s3-us-west-2.amazonaws.com",        // legacy dash
    "s3.us-east-1.amazonaws.com",                  // path style
    "s3.amazonaws.com",
    "s3-us-west-2.amazonaws.com",
    "my-bucket.s3.dualstack.us-east-1.amazonaws.com",
    "s3.dualstack.us-east-1.amazonaws.com",
    "my-bucket.s3-fips.us-gov-west-1.amazonaws.com",
    "s3-fips.dualstack.us-east-1.amazonaws.com",
    "my-bucket.s3-accelerate.amazonaws.com",
    "my-bucket.s3-accelerate.dualstack.amazonaws.com",
    "my-ap-123456789012.s3-accesspoint.us-east-1.amazonaws.com",
    "my-ap-123456789012.s3-accesspoint.dualstack.us-east-1.amazonaws.com",
    "my-ap-123456789012.s3-accesspoint-fips.us-east-1.amazonaws.com",
    "my-bucket.s3.cn-north-1.amazonaws.com.cn",
    "s3.cn-northwest-1.amazonaws.com.cn",
    "MY-BUCKET.S3.US-EAST-1.AMAZONAWS.COM",       // host names ignore case
  };
  for (const auto & host : hosts) {
    EXPECT_EQ(check_s3_presigned_url("https://" + host + "/key.mcap" + query()), "") << host;
  }
}

TEST(S3PresignedUrlTest, PortAndFragmentAreHarmless)
{
  EXPECT_EQ(
    check_s3_presigned_url("https://b.s3.amazonaws.com:443/k" + query() + "#frag"), "");
  EXPECT_EQ(check_s3_presigned_url("HTTPS://b.s3.amazonaws.com/k" + query()), "");
}

TEST(S3PresignedUrlTest, SignatureVersion2IsAcceptedWithItsParameters)
{
  const std::string base = "https://b.s3.amazonaws.com/k?";
  EXPECT_EQ(check_s3_presigned_url(base + "AWSAccessKeyId=AKIA&Expires=1&Signature=abc"), "");
  EXPECT_NE(check_s3_presigned_url(base + "Signature=abc"), "") << "needs the key and expiry";
}

TEST(S3PresignedUrlTest, OnlyHttpsIsAccepted)
{
  EXPECT_NE(check_s3_presigned_url("http://b.s3.amazonaws.com/k" + query()), "");
  EXPECT_NE(check_s3_presigned_url("ftp://b.s3.amazonaws.com/k" + query()), "");
  EXPECT_NE(check_s3_presigned_url("//b.s3.amazonaws.com/k" + query()), "");
  EXPECT_NE(check_s3_presigned_url("b.s3.amazonaws.com/k" + query()), "");
  EXPECT_NE(check_s3_presigned_url(""), "");
}

TEST(S3PresignedUrlTest, HostsThatAreNotS3AreRefused)
{
  const std::vector<std::string> hosts = {
    "example.com",
    "s3.amazonaws.com.evil.com",                  // S3 name inside another domain
    "evil.com.s3.amazonaws.com.evil.com",
    "evil-s3.amazonaws.com.attacker.net",
    "notamazonaws.com",
    "amazonaws.com",
    "s3.amazonaws.com.cn.evil.com",
    "my-bucket.s3-website.us-east-1.amazonaws.com",   // static website: not PutObject
    "my-bucket.s3-website-us-east-1.amazonaws.com",
    "s3-control.us-east-1.amazonaws.com",
    "s3tables.us-east-1.amazonaws.com",
    "abc.execute-api.us-east-1.amazonaws.com",         // another AWS service
    "abc.s3.execute-api.us-east-1.amazonaws.com",
    "dynamodb.us-east-1.amazonaws.com",
    "my-bucket.s3.not-a-region.amazonaws.com",
    "s3.us-east-1.amazonaws.com.evil.amazonaws.com.x",
    "localhost",
    "127.0.0.1",
    "169.254.169.254",
    "[::1]",
    "",
  };
  for (const auto & host : hosts) {
    EXPECT_NE(check_s3_presigned_url("https://" + host + "/k" + query()), "") << host;
  }
}

TEST(S3PresignedUrlTest, TricksToPointElsewhereAreRefused)
{
  const std::vector<std::string> urls = {
    // user information: the real host is after the @
    "https://b.s3.amazonaws.com@evil.com/k" + query(),
    "https://b.s3.amazonaws.com:pw@evil.com/k" + query(),
    "https://user@b.s3.amazonaws.com/k" + query(),
    // other ports
    "https://b.s3.amazonaws.com:8443/k" + query(),
    "https://b.s3.amazonaws.com:/k" + query(),
    // a backslash that some parsers read as a slash
    "https://evil.com\\@b.s3.amazonaws.com/k" + query(),
    "https://b.s3.amazonaws.com\\.evil.com/k" + query(),
    // whitespace and control characters
    "https://b.s3.amazonaws.com /k" + query(),
    "https://b.s3.amazonaws.com\r\nHost: evil.com/k" + query(),
    "https://b.s3.amazonaws.com/k\t" + query(),
    // non-ASCII
    "https://b.s3.amazonaws.com/k\xc3\xa9" + query(),
    "https://b.s3.amazonaws.c\xd0\xbe" "m/k" + query(),
    // the S3 name only in the path, query or fragment
    "https://evil.com/b.s3.amazonaws.com" + query(),
    "https://evil.com/?h=b.s3.amazonaws.com&X-Amz-Signature=a",
    "https://evil.com#b.s3.amazonaws.com" + query(),
    "https://evil.com?x=@b.s3.amazonaws.com&X-Amz-Signature=a",
  };
  for (const auto & url : urls) {
    EXPECT_NE(check_s3_presigned_url(url), "") << url;
  }
}

TEST(S3PresignedUrlTest, AnUrlWithoutASignatureIsRefused)
{
  EXPECT_NE(check_s3_presigned_url("https://b.s3.amazonaws.com/k"), "");
  EXPECT_NE(check_s3_presigned_url("https://b.s3.amazonaws.com/k?versionId=1"), "");
  EXPECT_NE(check_s3_presigned_url("https://b.s3.amazonaws.com/k?X-Amz-Signature="), "");
  EXPECT_NE(check_s3_presigned_url("https://b.s3.amazonaws.com/k?X-Amz-Signature"), "");
  // The signature has to be in the query, not elsewhere.
  EXPECT_NE(check_s3_presigned_url("https://b.s3.amazonaws.com/X-Amz-Signature=a"), "");
  EXPECT_NE(check_s3_presigned_url("https://b.s3.amazonaws.com/k#X-Amz-Signature=a"), "");
}

TEST(S3PresignedUrlTest, ParameterNamesIgnoreCase)
{
  EXPECT_EQ(check_s3_presigned_url("https://b.s3.amazonaws.com/k?x-amz-signature=a"), "");
}

TEST(S3PresignedUrlTest, TheReasonSaysWhatIsWrong)
{
  EXPECT_NE(
    check_s3_presigned_url("http://b.s3.amazonaws.com/k" + query()).find("https"),
    std::string::npos);
  EXPECT_NE(
    check_s3_presigned_url("https://example.com/k" + query()).find("S3"), std::string::npos);
  EXPECT_NE(
    check_s3_presigned_url("https://b.s3.amazonaws.com/k").find("presigned"), std::string::npos);
  EXPECT_NE(
    check_s3_presigned_url("https://u@b.s3.amazonaws.com/k" + query()).find("user"),
    std::string::npos);
}
