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

#include "aws_iot_bridge/common/json_util.hpp"
#include "aws_iot_bridge/common/topics_allowlist.hpp"
#include "json/json.h"

using aws_iot_bridge::common::parse_topics_allowlist;
using aws_iot_bridge::common::topic_filters_overlap;
using aws_iot_bridge::common::TopicDirection;
using aws_iot_bridge::common::TopicMapping;
using aws_iot_bridge::transport::Qos;
using Lines = std::vector<std::string>;

namespace
{
// The mappings of \p allowlist (a JSON array, as text), for a bridge in
// \p bridge_namespace.
std::vector<TopicMapping> mappings_of(
  const std::string & allowlist, Lines & warnings,
  const std::string & bridge_namespace = "/aws_iot_bridge")
{
  Json::Value doc;
  std::string error;
  EXPECT_TRUE(aws_iot_bridge::common::parse_json(allowlist, doc, error)) << error;
  return parse_topics_allowlist(doc, "robot-7", bridge_namespace, warnings);
}

// The warning for a from_ros_topic /t row skipped because of \p why.
std::string skipped(const std::string & why)
{
  return "from_ros_topic /t: skipped; " + why;
}

// The ROS topics of \p m, in order.
Lines ros_topics(const std::vector<TopicMapping> & m)
{
  Lines out;
  for (const auto & mapping : m) {
    out.push_back(mapping.ros_topic);
  }
  return out;
}
}  // namespace

TEST(ParseTopicsAllowlistTest, RowsBecomeMappings)
{
  Lines warnings;
  const auto m = mappings_of(
    R"([
      {"from_ros_topic":"/odom","iot_topic":"telemetry/{thing}/odom/{thing}","qos":1,
       "throttle_hz":5.5},
      {"to_ros_topic":"/cmd_vel","iot_topic_filter":"cmd/{thing}/+","qos":0},
      {"from_ros_topic":"/status","iot_topic":"status","qos":1.0,"throttle_hz":2}
    ])",
    warnings);
  EXPECT_TRUE(warnings.empty());
  ASSERT_EQ(m.size(), 3u);
  EXPECT_EQ(m[0].ros_topic, "/odom");
  EXPECT_EQ(m[0].iot_topic, "telemetry/robot-7/odom/robot-7");
  EXPECT_EQ(m[0].direction, TopicDirection::FromRos);
  EXPECT_EQ(m[0].qos, Qos::AtLeastOnce);
  EXPECT_DOUBLE_EQ(m[0].throttle_hz, 5.5);
  EXPECT_EQ(m[1].ros_topic, "/cmd_vel");
  EXPECT_EQ(m[1].iot_topic, "cmd/robot-7/+");
  EXPECT_EQ(m[1].direction, TopicDirection::ToRos);
  EXPECT_EQ(m[1].qos, Qos::AtMostOnce);
  EXPECT_EQ(m[2].qos, Qos::AtLeastOnce);
  EXPECT_DOUBLE_EQ(m[2].throttle_hz, 2.0);
}

TEST(ParseTopicsAllowlistTest, OptionalFieldsDefaultByDirection)
{
  Lines warnings;
  const auto m = mappings_of(
    R"([
      {"from_ros_topic":"/up","iot_topic":"x"},
      {"to_ros_topic":"/down","iot_topic_filter":"y"},
      {"from_ros_topic":"/unthrottled","iot_topic":"z","throttle_hz":0}
    ])",
    warnings);
  ASSERT_EQ(m.size(), 3u);
  EXPECT_EQ(m[0].qos, Qos::AtMostOnce);
  EXPECT_DOUBLE_EQ(m[0].throttle_hz, 1.0);
  EXPECT_EQ(m[1].qos, Qos::AtLeastOnce);
  EXPECT_DOUBLE_EQ(m[1].throttle_hz, 0.0);
  EXPECT_DOUBLE_EQ(m[2].throttle_hz, 0.0);
}

TEST(ParseTopicsAllowlistTest, ANonArrayHasNoMappings)
{
  for (const char * allowlist : {"{}", "null", "5"}) {
    Lines warnings;
    EXPECT_TRUE(mappings_of(allowlist, warnings).empty()) << allowlist;
    EXPECT_TRUE(warnings.empty());
  }
}

TEST(ParseTopicsAllowlistTest, RowsWithoutExactlyOneRosTopicAreSkipped)
{
  Lines warnings;
  const auto m = mappings_of(
    R"([
      "/odom", 5, {},
      {"iot_topic":"x"},
      {"ros_topic":"/t","iot_topic":"x"},
      {"from_ros_topic":"/t","to_ros_topic":"/u","iot_topic":"x"},
      {"from_ros_topic":{},"iot_topic":"x"},
      {"to_ros_topic":"","iot_topic_filter":"x"},
      {"from_ros_topic":"/ok","iot_topic":"ok"}
    ])",
    warnings);
  EXPECT_EQ(ros_topics(m), (Lines{"/ok"}));
  EXPECT_EQ(
    warnings, Lines(
      8, "skipping a topics_bridge row without exactly one of \"from_ros_topic\" and "
      "\"to_ros_topic\" (a string)"));
}

TEST(ParseTopicsAllowlistTest, RowsWithABadFieldAreSkipped)
{
  Lines warnings;
  const auto m = mappings_of(
    R"([
      {"from_ros_topic":"/t","iot_topic":"x","direction":"to_cloud"},
      {"from_ros_topic":"/t","iot_topic":"x","typo":1},
      {"from_ros_topic":"/t","iot_topic_filter":"x"},
      {"from_ros_topic":"/t"},
      {"from_ros_topic":"/t","iot_topic":""},
      {"from_ros_topic":"/t","iot_topic":5},
      {"from_ros_topic":"/t","iot_topic":"a/+/b"},
      {"from_ros_topic":"/t","iot_topic":"a/#"},
      {"from_ros_topic":"/t","iot_topic":"x","qos":2},
      {"from_ros_topic":"/t","iot_topic":"x","qos":-1},
      {"from_ros_topic":"/t","iot_topic":"x","qos":1.7},
      {"from_ros_topic":"/t","iot_topic":"x","qos":true},
      {"from_ros_topic":"/t","iot_topic":"x","qos":"1"},
      {"from_ros_topic":"/t","iot_topic":"x","throttle_hz":"5"},
      {"from_ros_topic":"/t","iot_topic":"x","throttle_hz":true},
      {"from_ros_topic":"/t","iot_topic":"x","throttle_hz":-1}
    ])",
    warnings);
  EXPECT_TRUE(m.empty());
  const std::string needs = "needs an \"iot_topic\" string";
  const std::string wildcard =
    "\"iot_topic\" must not contain '+' or '#' (AWS IoT refuses a publish to it)";
  const std::string qos = "\"qos\" must be 0 or 1";
  const std::string throttle = "\"throttle_hz\" must be a number >= 0";
  EXPECT_EQ(
    warnings, (Lines{
    skipped("unexpected key \"direction\""), skipped("unexpected key \"typo\""),
    skipped("unexpected key \"iot_topic_filter\""), skipped(needs), skipped(needs),
    skipped(needs), skipped(wildcard), skipped(wildcard),
    skipped(qos), skipped(qos), skipped(qos), skipped(qos), skipped(qos),
    skipped(throttle), skipped(throttle), skipped(throttle)}));
}

TEST(ParseTopicsAllowlistTest, ToRosRowsTakeAFilterAndNoThrottle)
{
  Lines warnings;
  const auto m = mappings_of(
    R"([
      {"to_ros_topic":"/a","iot_topic":"x"},
      {"to_ros_topic":"/b","iot_topic_filter":"x","throttle_hz":1},
      {"to_ros_topic":"/c","iot_topic_filter":"a/b+"},
      {"to_ros_topic":"/d","iot_topic_filter":"a/#/b"},
      {"to_ros_topic":"/e","iot_topic_filter":"cmd/+/goal/#"}
    ])",
    warnings);
  EXPECT_EQ(ros_topics(m), (Lines{"/e"}));
  EXPECT_EQ(
    warnings, (Lines{
    "to_ros_topic /a: skipped; unexpected key \"iot_topic\"",
    "to_ros_topic /b: skipped; unexpected key \"throttle_hz\"",
    "to_ros_topic /c: skipped; \"iot_topic_filter\" is not a valid MQTT topic filter: "
    "'+' and '#' must each be a whole level",
    "to_ros_topic /d: skipped; \"iot_topic_filter\" is not a valid MQTT topic filter: "
    "'#' must be the last level"}));
}

TEST(ParseTopicsAllowlistTest, ARosTopicIsBridgedByOneRowOnly)
{
  Lines warnings;
  const auto m = mappings_of(
    R"([
      {"from_ros_topic":"/t","iot_topic":"x"},
      {"from_ros_topic":"/t","iot_topic":"y"},
      {"to_ros_topic":"/t","iot_topic_filter":"z"}
    ])",
    warnings);
  ASSERT_EQ(m.size(), 1u);
  EXPECT_EQ(m[0].iot_topic, "x");
  EXPECT_EQ(
    warnings, (Lines{
    skipped("an earlier row already bridges this ROS topic"),
    "to_ros_topic /t: skipped; an earlier row already bridges this ROS topic"}));
}

TEST(ParseTopicsAllowlistTest, RowsWhoseIotTopicsOverlapAnEarlierRowAreSkipped)
{
  Lines warnings;
  const auto m = mappings_of(
    R"([
      {"from_ros_topic":"/a","iot_topic":"telemetry/{thing}/a"},
      {"from_ros_topic":"/b","iot_topic":"telemetry/robot-7/a"},
      {"to_ros_topic":"/c","iot_topic_filter":"telemetry/+/a"},
      {"to_ros_topic":"/d","iot_topic_filter":"cmd/+/goal"},
      {"to_ros_topic":"/e","iot_topic_filter":"cmd/#"},
      {"from_ros_topic":"/f","iot_topic":"cmd/robot-7/goal"},
      {"to_ros_topic":"/g","iot_topic_filter":"cmd/robot-7/other"}
    ])",
    warnings);
  EXPECT_EQ(ros_topics(m), (Lines{"/a", "/d", "/g"}));
  EXPECT_EQ(
    warnings, (Lines{
    "from_ros_topic /b: skipped; its IoT topic overlaps that of the row for /a",
    "to_ros_topic /c: skipped; its IoT topic overlaps that of the row for /a",
    "to_ros_topic /e: skipped; its IoT topic overlaps that of the row for /d",
    "from_ros_topic /f: skipped; its IoT topic overlaps that of the row for /d"}));
}

TEST(ParseTopicsAllowlistTest, InvalidRosTopicNamesAreSkipped)
{
  Lines warnings;
  const auto m = mappings_of(
    R"([
      {"from_ros_topic":"bad name","iot_topic":"a"},
      {"from_ros_topic":"/a//b","iot_topic":"b"},
      {"from_ros_topic":"/9lives","iot_topic":"c"},
      {"from_ros_topic":"~/private","iot_topic":"d"}
    ])",
    warnings);
  EXPECT_EQ(ros_topics(m), (Lines{"~/private"}));
  ASSERT_EQ(warnings.size(), 4u);
  EXPECT_EQ(
    warnings[0],
    "from_ros_topic bad name: skipped; not a valid ROS topic name: topic name must not "
    "contain characters other than alphanumerics, '_', '~', '{', or '}'");
  EXPECT_NE(warnings[1].find("must not contain repeated '/'"), std::string::npos);
  EXPECT_NE(warnings[2].find("must not start with a number"), std::string::npos);
  EXPECT_NE(warnings[3].find("relative from_ros_topic '~/private'"), std::string::npos);
}

// The cloud must not publish as the bridge: a to_ros_topic in the bridge's
// namespace, or relative (it resolves there), is refused. The same topic from
// ROS, and a name that only starts with the namespace's text, are kept.
TEST(ParseTopicsAllowlistTest, TheBridgesOwnAndRelativeToRosTopicsAreRefused)
{
  Lines warnings;
  const auto m = mappings_of(
    R"([
      {"to_ros_topic":"/aws_iot_bridge/connected","iot_topic_filter":"a"},
      {"to_ros_topic":"/aws_iot_bridge","iot_topic_filter":"b"},
      {"to_ros_topic":"odom","iot_topic_filter":"c"},
      {"to_ros_topic":"~/private","iot_topic_filter":"d"},
      {"to_ros_topic":"/aws_iot_bridge_other","iot_topic_filter":"e"},
      {"from_ros_topic":"/aws_iot_bridge/connected","iot_topic":"f"}
    ])",
    warnings);
  EXPECT_EQ(ros_topics(m), (Lines{"/aws_iot_bridge_other", "/aws_iot_bridge/connected"}));
  const std::string why =
    ": skipped; a topic in the bridge's namespace /aws_iot_bridge (or a relative name, which "
    "resolves into it): the cloud would publish as the bridge";
  EXPECT_EQ(
    warnings, (Lines{
    "to_ros_topic /aws_iot_bridge/connected" + why, "to_ros_topic /aws_iot_bridge" + why,
    "to_ros_topic odom" + why, "to_ros_topic ~/private" + why}));
}

TEST(ParseTopicsAllowlistTest, UnderAPushedNamespaceTheBridgesNamespaceIsRefused)
{
  Lines warnings;
  const auto m = mappings_of(
    R"([
      {"to_ros_topic":"/robot1/aws_iot_bridge/connected","iot_topic_filter":"a"},
      {"to_ros_topic":"/aws_iot_bridge/connected","iot_topic_filter":"b"}
    ])",
    warnings, "/robot1/aws_iot_bridge");
  EXPECT_EQ(ros_topics(m), (Lines{"/aws_iot_bridge/connected"}));
  ASSERT_EQ(warnings.size(), 1u);
  EXPECT_EQ(warnings[0].rfind("to_ros_topic /robot1/aws_iot_bridge/connected: skipped; ", 0), 0u);
}

// The bridge reads /parameter_events and /diagnostics, so the cloud must not
// publish on them; from ROS they are bridged as any topic.
TEST(ParseTopicsAllowlistTest, TopicsTheBridgeReadsAreRefusedToRos)
{
  Lines warnings;
  const auto m = mappings_of(
    R"([
      {"to_ros_topic":"/parameter_events","iot_topic_filter":"a"},
      {"to_ros_topic":"/diagnostics","iot_topic_filter":"b"},
      {"from_ros_topic":"/diagnostics","iot_topic":"c"}
    ])",
    warnings);
  EXPECT_EQ(ros_topics(m), (Lines{"/diagnostics"}));
  EXPECT_EQ(m[0].direction, TopicDirection::FromRos);
  EXPECT_EQ(
    warnings, (Lines{
    "to_ros_topic /parameter_events: skipped; the parameters bridge reads it: the cloud would "
    "forge parameter changes",
    "to_ros_topic /diagnostics: skipped; the diagnostics reporter reads it: the cloud would "
    "forge the robot's diagnostics, and they would return to the cloud"}));
}

TEST(TopicFiltersOverlapTest, TopicsOverlapOnlyThemselves)
{
  EXPECT_TRUE(topic_filters_overlap("a/b", "a/b"));
  EXPECT_FALSE(topic_filters_overlap("a/b", "a/c"));
  EXPECT_FALSE(topic_filters_overlap("a/b", "a/b/c"));
  EXPECT_FALSE(topic_filters_overlap("a", "a/"));
  EXPECT_FALSE(topic_filters_overlap("", "a"));
}

TEST(TopicFiltersOverlapTest, WildcardsMatchLevels)
{
  EXPECT_TRUE(topic_filters_overlap("a/+", "a/b"));
  EXPECT_TRUE(topic_filters_overlap("a/b", "+/b"));
  EXPECT_TRUE(topic_filters_overlap("a/+/c", "+/b/+"));
  EXPECT_FALSE(topic_filters_overlap("a/+/c", "a/b/d"));
  EXPECT_FALSE(topic_filters_overlap("a/+", "a/b/c"));
  EXPECT_TRUE(topic_filters_overlap("a/#", "a/b/c"));
  EXPECT_TRUE(topic_filters_overlap("a/#", "a"));  // '#' includes the parent level
  EXPECT_TRUE(topic_filters_overlap("a", "a/#"));
  EXPECT_FALSE(topic_filters_overlap("a/#", "b"));
  EXPECT_TRUE(topic_filters_overlap("#", "x/y"));
  EXPECT_TRUE(topic_filters_overlap("a/+/#", "a/b"));
  EXPECT_FALSE(topic_filters_overlap("a/b/#", "a"));
}

TEST(TopicFiltersOverlapTest, AWildcardFirstLevelMeetsNoDollarTopic)
{
  EXPECT_FALSE(topic_filters_overlap("+/things/x", "$aws/things/x"));
  EXPECT_FALSE(topic_filters_overlap("$aws/x", "#"));
  EXPECT_TRUE(topic_filters_overlap("$aws/+", "$aws/x"));
}
