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

#include <chrono>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "aws_iot_bridge/common/json_util.hpp"
#include "aws_iot_bridge/common/service_command_runner.hpp"
#include "json/json.h"
#include "rclcpp/logger.hpp"

using aws_iot_bridge::common::parse_services_allowlist;
using aws_iot_bridge::common::ServiceCommandRunner;
using namespace std::chrono_literals;
using Lines = std::vector<std::string>;

namespace
{
constexpr const char * kBridge = "/aws_iot_bridge";
constexpr const char * kS3Url =
  "https://bucket.s3.us-east-1.amazonaws.com/response.json?X-Amz-Signature=abc";

Json::Value parse(const std::string & text)
{
  Json::Value doc;
  std::string error;
  EXPECT_TRUE(aws_iot_bridge::common::parse_json(text, doc, error)) << error;
  return doc;
}
}  // namespace

// Records every action the runner takes, in order, as one line each. Queries
// (service_ready, response_ready, service_failed, response_json) answer from
// the fixture's state and are not recorded.
class ServiceCommandRunnerTest : public ::testing::Test
{
protected:
  ServiceCommandRunnerTest()
  {
    ServiceCommandRunner::Effects effects;
    effects.prepare = [this](const ServiceCommandRunner::Call & c, bool & bad_payload) {
        bad_payload = prepare_bad_payload_;
        record("prepare " + c.execution_id + " " + c.service_path + " " + c.ros_type + " " +
          aws_iot_bridge::common::dump_json(c.request));
        return prepare_error_;
      };
    effects.service_ready_since = [this](const std::string & id)
      -> std::optional<ServiceCommandRunner::Clock::time_point> {
        const auto it = ready_.find(id);
        if (it == ready_.end()) {
          return std::nullopt;
        }
        return it->second;
      };
    effects.send = [this](const std::string & id) {
        record("send " + id);
        return send_error_;
      };
    effects.response_ready = [this](const std::string & id) {
        return responses_.count(id) > 0;
      };
    effects.service_failed = [this](const std::string & id, std::string & message) {
        const auto it = failed_.find(id);
        if (it == failed_.end()) {
          return false;
        }
        message = it->second;
        return true;
      };
    effects.response_json = [this](const std::string & id, std::string & json) {
        json = responses_.at(id);
        return response_error_;
      };
    effects.upload = [this](const std::string & id, const std::string & url) {
        record("upload " + id + " " + url);
      };
    effects.abandon = [this](const std::string & id) {record("abandon " + id);};
    effects.respond = [this](const std::string & id, const std::string & json) {
        if (respond_throws_) {
          throw std::runtime_error("publish failed");
        }
        if (too_large_) {
          return false;
        }
        record("respond " + id + " " + json);
        return true;
      };
    effects.fail = [this](const std::string & id, const std::string & code,
      const std::string & reason) {
        record("fail " + id + " " + code + " " + reason);
      };
    effects.fail_with_result = [this](const std::string & id, const std::string & code,
      const std::string & reason, const std::string & json) {
        if (too_large_) {
          return false;
        }
        record("fail " + id + " " + code + " " + reason + " " + json);
        return true;
      };
    runner_ = std::make_unique<ServiceCommandRunner>(
      effects, std::vector<ServiceCommandRunner::Mapping>{{"/toggle", "std_srvs/srv/SetBool", 5}},
      rclcpp::get_logger("test"));
  }

  void record(const std::string & line) {effects_.push_back(line);}

  // The effects since the last call.
  Lines take()
  {
    Lines out;
    out.swap(effects_);
    return out;
  }

  // Execution \p id received; effects cleared.
  void received(const std::string & id, const std::string & payload)
  {
    runner_->received(id, payload, t0_);
    take();
  }
  // ... and its request sent.
  void sent(const std::string & id, const std::string & payload)
  {
    received(id, payload);
    ready_[id] = long_ago_;
    runner_->tick(t0_);
    take();
  }

  std::unique_ptr<ServiceCommandRunner> runner_;
  Lines effects_;
  std::string prepare_error_;
  bool prepare_bad_payload_ = false;
  std::string send_error_;
  std::string response_error_;
  bool too_large_ = false;  // respond() and fail_with_result() refuse the response
  bool respond_throws_ = false;
  // Since when each execution's service has been ready.
  std::map<std::string, ServiceCommandRunner::Clock::time_point> ready_;
  std::map<std::string, std::string> responses_;
  std::map<std::string, std::string> failed_;  // responses with success false: their message
  const ServiceCommandRunner::Clock::time_point t0_ =
    ServiceCommandRunner::Clock::time_point{} + 1h;
  // A service ready since long before: a request to it goes at once.
  const ServiceCommandRunner::Clock::time_point long_ago_ = t0_ - 10min;
};

constexpr const char * kToggle = R"({"ros_service":"/toggle"})";

// ---- An execution that runs to its end ----
TEST_F(ServiceCommandRunnerTest, ExecutionCallsItsServiceAndReturnsTheResponse)
{
  runner_->received("e1", R"({"ros_service":"/toggle","request":{"data":true}})", t0_);
  EXPECT_EQ(take(), (Lines{R"(prepare e1 /toggle std_srvs/srv/SetBool {"data":true})"}));
  EXPECT_EQ(runner_->in_flight(), 1u);

  runner_->tick(t0_ + 1s);
  EXPECT_TRUE(take().empty()) << "sent before the service was ready";

  ready_["e1"] = long_ago_;
  runner_->tick(t0_ + 2s);
  EXPECT_EQ(take(), (Lines{"send e1"}));
  runner_->tick(t0_ + 3s);
  EXPECT_TRUE(take().empty()) << "sent twice, or answered before the response";

  responses_["e1"] = R"({"success":true})";
  runner_->tick(t0_ + 4s);
  EXPECT_EQ(take(), (Lines{R"(respond e1 {"success":true})", "abandon e1"}));
  EXPECT_EQ(runner_->in_flight(), 0u);
}

// A service with an empty request needs no `request`.
TEST_F(ServiceCommandRunnerTest, RequestMayBeLeftOut)
{
  runner_->received("e1", kToggle, t0_);
  EXPECT_EQ(take(), (Lines{"prepare e1 /toggle std_srvs/srv/SetBool {}"}));
}

// Executions are independent: each is sent and answered on its own.
TEST_F(ServiceCommandRunnerTest, SeveralExecutionsAreInFlightAtOnce)
{
  received("e1", kToggle);
  runner_->received("e2", kToggle, t0_);
  take();
  EXPECT_EQ(runner_->in_flight(), 2u);

  ready_["e2"] = long_ago_;
  runner_->tick(t0_);
  EXPECT_EQ(take(), (Lines{"send e2"}));
  responses_["e2"] = "{}";
  runner_->tick(t0_);
  EXPECT_EQ(take(), (Lines{"respond e2 {}", "abandon e2"}));
  EXPECT_EQ(runner_->in_flight(), 1u);
}

// ---- Choosing the service ----
TEST_F(ServiceCommandRunnerTest, PayloadWithoutAServiceFails)
{
  runner_->received("e1", "{}", t0_);
  runner_->received("e2", "", t0_);
  runner_->received("e3", R"({"request":{"data":true}})", t0_);
  const std::string missing = " MISSING_ROS_SERVICE payload has no 'ros_service'";
  EXPECT_EQ(take(), (Lines{"fail e1" + missing, "fail e2" + missing, "fail e3" + missing}));
}

TEST_F(ServiceCommandRunnerTest, ServiceThatIsNotAllowlistedFails)
{
  runner_->received("e1", R"({"ros_service":"/toggle_other"})", t0_);
  EXPECT_EQ(
    take(), (Lines{"fail e1 NOT_ALLOWLISTED ros_service '/toggle_other' is not allowlisted"}));
}

TEST_F(ServiceCommandRunnerTest, BadPayloadsFail)
{
  const std::vector<std::pair<std::string, std::string>> cases = {
    {"not json", "payload is not a JSON object"},
    {"[1,2]", "payload is not a JSON object"},
    {R"({"ros_service":7})", "'ros_service' must be a string"},
    {R"({"ros_service":"/toggle","data":true})", "unexpected key 'data'"},
    {R"({"ros_service":"/toggle","request":[true]})", "'request' must be an object"},
    {R"({"ros_service":"/toggle","response_s3_presigned_url":true})",
      "'response_s3_presigned_url' must be a string"},
    {R"({"ros_service":"/toggle","response_s3_presigned_url":"https://example.com/x"})",
      "'response_s3_presigned_url': the URL's host is not an Amazon S3 endpoint"},
    {R"({"ros_service":"/toggle","response_s3_presigned_url":"https://b.s3.amazonaws.com/x"})",
      "'response_s3_presigned_url': the URL is not presigned (it has no signature in its query)"},
    {R"({"ros_service":"/toggle","response_s3_presigned_url":""})",
      "'response_s3_presigned_url': the URL must start with https://"},
  };
  for (const auto & [payload, reason] : cases) {
    runner_->received("e", payload, t0_);
    EXPECT_EQ(take(), (Lines{"fail e BAD_PAYLOAD " + reason})) << payload;
  }
  EXPECT_EQ(runner_->in_flight(), 0u);
}

// ---- A service that has only just become ready ----
// It may not know the bridge's client yet and drop the request: the request
// waits until the service has been ready for kServiceSettle.
TEST_F(ServiceCommandRunnerTest, RequestWaitsUntilTheServiceHasBeenReadyForAWhile)
{
  received("e1", kToggle);
  ready_["e1"] = t0_ + 2s;
  runner_->tick(t0_ + 2s);
  EXPECT_TRUE(take().empty()) << "sent to a service that has only just become ready";
  EXPECT_EQ(runner_->next_deadline(), t0_ + 2s + ServiceCommandRunner::kServiceSettle);
  runner_->tick(t0_ + 2s + ServiceCommandRunner::kServiceSettle - 1ms);
  EXPECT_TRUE(take().empty());
  runner_->tick(t0_ + 2s + ServiceCommandRunner::kServiceSettle);
  EXPECT_EQ(take(), (Lines{"send e1"}));
}

// It is there: waiting out the settle time does not make it unavailable.
TEST_F(ServiceCommandRunnerTest, ServiceThatBecomesReadyJustBeforeTheDeadlineIsCalled)
{
  received("e1", kToggle);  // 5 s to appear
  ready_["e1"] = t0_ + 4900ms;
  runner_->tick(t0_ + 5s);
  EXPECT_TRUE(take().empty());
  runner_->tick(t0_ + 5900ms);
  EXPECT_EQ(take(), (Lines{"send e1"}));
}

// A service that goes away while the request waits starts the wait again.
TEST_F(ServiceCommandRunnerTest, ServiceThatGoesAwayWhileSettlingIsWaitedForAgain)
{
  received("e1", kToggle);
  ready_["e1"] = t0_;
  runner_->tick(t0_ + 500ms);
  ready_.erase("e1");
  runner_->tick(t0_ + 1500ms);
  EXPECT_TRUE(take().empty());
  EXPECT_EQ(runner_->next_deadline(), t0_ + 5s);  // back to waiting for it to appear
  ready_["e1"] = t0_ + 2s;
  runner_->tick(t0_ + 2500ms);
  EXPECT_TRUE(take().empty());
  runner_->tick(t0_ + 3s);
  EXPECT_EQ(take(), (Lines{"send e1"}));
}

// ---- Failures on the ROS side ----
TEST_F(ServiceCommandRunnerTest, RequestThatCannotBeBuiltFails)
{
  prepare_error_ = "no such field 'x'";
  runner_->received("e1", R"({"ros_service":"/toggle","request":{"x":1}})", t0_);
  EXPECT_EQ(
    take(), (Lines{
    R"(prepare e1 /toggle std_srvs/srv/SetBool {"x":1})",
    "fail e1 BRIDGE_ERROR no such field 'x'"}));
  EXPECT_EQ(runner_->in_flight(), 0u);
}

// ... and when it is the sender's fault, it is said so.
TEST_F(ServiceCommandRunnerTest, RequestThatDoesNotFitTheTypeIsABadPayload)
{
  prepare_error_ = "data: expected a boolean, got \"yes\"";
  prepare_bad_payload_ = true;
  runner_->received("e1", R"({"ros_service":"/toggle","request":{"data":"yes"}})", t0_);
  EXPECT_EQ(
    take(), (Lines{
    R"(prepare e1 /toggle std_srvs/srv/SetBool {"data":"yes"})",
    "fail e1 BAD_PAYLOAD data: expected a boolean, got \"yes\""}));
  EXPECT_EQ(runner_->in_flight(), 0u);
}

// The service has timeout_sec to appear.
TEST_F(ServiceCommandRunnerTest, ServiceThatNeverAppearsFails)
{
  received("e1", kToggle);
  runner_->tick(t0_ + 4999ms);
  EXPECT_TRUE(take().empty());
  runner_->tick(t0_ + 5s);
  EXPECT_EQ(
    take(), (Lines{
    "fail e1 SERVICE_UNAVAILABLE ROS service not available: /toggle", "abandon e1"}));
  EXPECT_EQ(runner_->in_flight(), 0u);
}

TEST_F(ServiceCommandRunnerTest, RequestThatCannotBeSentFails)
{
  received("e1", kToggle);
  send_error_ = "client gone";
  ready_["e1"] = long_ago_;
  runner_->tick(t0_);
  EXPECT_EQ(take(), (Lines{"send e1", "fail e1 BRIDGE_ERROR client gone", "abandon e1"}));
}

// ... then timeout_sec, from when it was sent, to answer.
TEST_F(ServiceCommandRunnerTest, ServiceThatDoesNotAnswerTimesOut)
{
  received("e1", kToggle);
  ready_["e1"] = long_ago_;
  runner_->tick(t0_ + 4s);
  take();
  runner_->tick(t0_ + 8999ms);
  EXPECT_TRUE(take().empty()) << "timed out from receipt, not from sending";
  runner_->tick(t0_ + 9s);
  EXPECT_EQ(take(), (Lines{"fail e1 TIMEOUT ROS service call timed out", "abandon e1"}));
}

// The owner ticks the runner at next_deadline() (and when a service appears or
// a response arrives), so it must say when: the earliest of the executions'.
TEST_F(ServiceCommandRunnerTest, NextDeadlineIsTheEarliestOfTheExecutions)
{
  EXPECT_FALSE(runner_->next_deadline());
  received("e1", kToggle);
  EXPECT_EQ(runner_->next_deadline(), t0_ + 5s);
  ready_["e1"] = long_ago_;
  runner_->tick(t0_ + 2s);  // sent: it has 5 s to answer from now
  runner_->received("e2", kToggle, t0_ + 3s);
  EXPECT_EQ(runner_->next_deadline(), t0_ + 7s);
  responses_["e1"] = "{}";
  runner_->tick(t0_ + 4s);  // e1 answered
  EXPECT_EQ(runner_->next_deadline(), t0_ + 8s);
}

TEST_F(ServiceCommandRunnerTest, ResponseThatCannotBeConvertedFails)
{
  sent("e1", kToggle);
  responses_["e1"] = "";
  response_error_ = "bad response";
  runner_->tick(t0_);
  EXPECT_EQ(take(), (Lines{"fail e1 BRIDGE_ERROR bad response", "abandon e1"}));
}

// ---- A service that says it failed ----
TEST_F(ServiceCommandRunnerTest, ResponseWithSuccessFalseFailsWithTheResponse)
{
  sent("e1", kToggle);
  responses_["e1"] = R"({"success":false,"message":"motor disabled"})";
  failed_["e1"] = "motor disabled";
  runner_->tick(t0_);
  EXPECT_EQ(
    take(), (Lines{
    R"(fail e1 SERVICE_REPORTED_FAILURE motor disabled {"success":false,"message":"motor disabled"})",
    "abandon e1"}));
}

TEST_F(ServiceCommandRunnerTest, ResponseWithSuccessFalseAndNoMessageNamesTheService)
{
  sent("e1", kToggle);
  responses_["e1"] = R"({"success":false})";
  failed_["e1"] = "";
  runner_->tick(t0_);
  EXPECT_EQ(
    take(), (Lines{
    R"(fail e1 SERVICE_REPORTED_FAILURE /toggle answered success: false {"success":false})",
    "abandon e1"}));
}

// The failure is still reported when the response does not fit, or cannot be
// converted.
TEST_F(ServiceCommandRunnerTest, ResponseWithSuccessFalseThatDoesNotFitFailsWithoutIt)
{
  sent("e1", kToggle);
  responses_["e1"] = R"({"success":false})";
  failed_["e1"] = "no";
  too_large_ = true;
  runner_->tick(t0_);
  EXPECT_EQ(take(), (Lines{"fail e1 SERVICE_REPORTED_FAILURE no", "abandon e1"}));

  sent("e2", kToggle);
  responses_["e2"] = "";
  failed_["e2"] = "no";
  response_error_ = "bad response";
  too_large_ = false;
  runner_->tick(t0_);
  EXPECT_EQ(take(), (Lines{"fail e2 SERVICE_REPORTED_FAILURE no", "abandon e2"}));
}

// A failure is reported, not uploaded: the response is in the result.
TEST_F(ServiceCommandRunnerTest, ResponseWithSuccessFalseIsNotUploaded)
{
  sent("e1",
    std::string(R"({"ros_service":"/toggle","response_s3_presigned_url":")") + kS3Url + R"("})");
  responses_["e1"] = R"({"success":false})";
  failed_["e1"] = "no";
  runner_->tick(t0_);
  EXPECT_EQ(
    take(), (Lines{R"(fail e1 SERVICE_REPORTED_FAILURE no {"success":false})", "abandon e1"}));
}

// ---- Returning the response ----
// Whether it fits is the Commands client's call (it knows the message).
TEST_F(ServiceCommandRunnerTest, ResponseTooLargeToSendFails)
{
  sent("e1", kToggle);
  responses_["e1"] = "[1,2,3]";
  too_large_ = true;
  runner_->tick(t0_);
  EXPECT_EQ(
    take(), (Lines{
    "fail e1 RESPONSE_TOO_LARGE response is 7 bytes of JSON, too large for the execution "
    "result; supply response_s3_presigned_url for the S3 return path", "abandon e1"}));
}

// An error while answering ends the call; left in place it would fail again on
// every tick.
TEST_F(ServiceCommandRunnerTest, AnErrorWhileAnsweringEndsTheCall)
{
  sent("e1", kToggle);
  responses_["e1"] = "{}";
  respond_throws_ = true;
  EXPECT_NO_THROW(runner_->tick(t0_));
  EXPECT_EQ(take(), (Lines{"fail e1 BRIDGE_ERROR publish failed", "abandon e1"}));
  EXPECT_EQ(runner_->in_flight(), 0u);
  EXPECT_NO_THROW(runner_->tick(t0_ + std::chrono::seconds(60)));
  EXPECT_TRUE(take().empty());
}

// With response_s3_presigned_url, the response is uploaded (before the call is
// abandoned) and the upload's end answers the execution.
TEST_F(ServiceCommandRunnerTest, ResponseIsUploadedWhenAskedTo)
{
  sent("e1",
    std::string(R"({"ros_service":"/toggle","response_s3_presigned_url":")") + kS3Url + R"("})");
  responses_["e1"] = "{}";
  runner_->tick(t0_);
  EXPECT_EQ(take(), (Lines{std::string("upload e1 ") + kS3Url, "abandon e1"}));
  EXPECT_EQ(runner_->in_flight(), 0u);

  runner_->upload_done("e1", true, "", 1234);
  EXPECT_EQ(take(), (Lines{R"(respond e1 {"uploaded":true,"bytes":1234})"}));
}

TEST_F(ServiceCommandRunnerTest, FailedUploadFails)
{
  runner_->upload_done("e1", false, "HTTP 403", 0);
  EXPECT_EQ(take(), (Lines{"fail e1 UPLOAD_FAILED HTTP 403"}));
}

// ---- The allowlist ----
namespace
{
// The services of \p allowlist (a JSON array, as text).
std::vector<ServiceCommandRunner::Mapping> allowlist_of(
  const std::string & allowlist, Lines & warnings)
{
  return parse_services_allowlist(parse(allowlist), kBridge, warnings);
}

Lines services_of(const std::vector<ServiceCommandRunner::Mapping> & allowlist)
{
  Lines out;
  for (const auto & mapping : allowlist) {
    out.push_back(mapping.ros_service);
  }
  return out;
}
}  // namespace

TEST(ParseServicesAllowlistTest, AnEmptyOrNonArrayAllowlistAllowsNothing)
{
  for (const char * allowlist : {"[]", "{}", "null"}) {
    Lines warnings;
    EXPECT_TRUE(allowlist_of(allowlist, warnings).empty()) << allowlist;
    EXPECT_TRUE(warnings.empty());
  }
}

TEST(ParseServicesAllowlistTest, EntriesTakeEffectInOrder)
{
  Lines warnings;
  const auto allowlist = allowlist_of(
    R"([
      {"ros_service":"/costmap/clear","ros_type":"std_srvs/srv/Trigger"},
      {"ros_service":"/rosbag2_recorder/snapshot","ros_type":"rosbag2_interfaces/srv/Snapshot",
       "timeout_sec":60}
    ])",
    warnings);
  EXPECT_TRUE(warnings.empty());
  EXPECT_EQ(services_of(allowlist), (Lines{"/costmap/clear", "/rosbag2_recorder/snapshot"}));
  EXPECT_EQ(allowlist[0].ros_type, "std_srvs/srv/Trigger");
  EXPECT_EQ(allowlist[0].timeout_sec, 10);
  EXPECT_EQ(allowlist[1].timeout_sec, 60);
}

TEST(ParseServicesAllowlistTest, BadEntriesAreSkippedWithAWarning)
{
  Lines warnings;
  const auto allowlist = allowlist_of(
    R"([
      "clear",
      {"command":"clear","ros_type":"std_srvs/srv/Trigger"},
      {"ros_service":"","ros_type":"std_srvs/srv/Trigger"},
      {"ros_service":1,"ros_type":"std_srvs/srv/Trigger"},
      {"ros_service":"/no_type"},
      {"ros_service":"/zero","ros_type":"std_srvs/srv/Trigger","timeout_sec":0},
      {"ros_service":"/text","ros_type":"std_srvs/srv/Trigger","timeout_sec":"5"},
      {"ros_service":"/aws_iot_bridge/container/_container/unload_node",
       "ros_type":"composition_interfaces/srv/UnloadNode"},
      {"ros_service":"/typo","ros_type":"std_srvs/srv/Trigger","timeout":5},
      {"ros_service":"/a/{node}/b","ros_type":"std_srvs/srv/Trigger"},
      {"ros_service":"{node}/snapshot","ros_type":"rosbag2_interfaces/srv/Snapshot"},
      {"ros_service":"/a b","ros_type":"std_srvs/srv/Trigger"},
      {"ros_service":"/a//b","ros_type":"std_srvs/srv/Trigger"},
      {"ros_service":"/ok","ros_type":"std_srvs/srv/Trigger"},
      {"ros_service":"/ok","ros_type":"std_srvs/srv/SetBool"}
    ])",
    warnings);
  ASSERT_EQ(services_of(allowlist), (Lines{"/ok"}));
  EXPECT_EQ(allowlist[0].ros_type, "std_srvs/srv/Trigger");  // the earlier entry applies
  const std::string no_service = "skipping an allowlist entry without a \"ros_service\" string";
  const std::string bad_timeout = ": skipped; \"timeout_sec\" must be a positive integer";
  const std::string bad_name =
    ": skipped; must be an absolute name of letters, digits, underscores and /";
  EXPECT_EQ(
    warnings, (Lines{
    no_service, no_service, no_service, no_service,
    "ros_service /no_type: skipped; \"ros_type\" must be a string",
    "ros_service /zero" + bad_timeout,
    "ros_service /text" + bad_timeout,
    "refusing ros_service /aws_iot_bridge/container/_container/unload_node: a service in "
    "the bridge's namespace /aws_iot_bridge (or a relative name, which resolves into it) could "
    "disable the bridge",
    "ros_service /typo: skipped; unexpected key \"timeout\"",
    "ros_service /a/{node}/b" + bad_name,
    "refusing ros_service {node}/snapshot: a service in the bridge's namespace /aws_iot_bridge "
    "(or a relative name, which resolves into it) could disable the bridge",
    "ros_service /a b" + bad_name,
    "ros_service /a//b" + bad_name,
    "ros_service /ok: skipped; listed twice, the earlier entry applies"}));
}

// A relative name would resolve into the bridge's namespace.
TEST(ParseServicesAllowlistTest, RelativeServiceIsRefused)
{
  Lines warnings;
  const auto allowlist = allowlist_of(
    R"([{"ros_service":"clear","ros_type":"std_srvs/srv/Trigger"}])", warnings);
  EXPECT_TRUE(allowlist.empty());
  ASSERT_EQ(warnings.size(), 1u);
  EXPECT_NE(warnings[0].find("refusing ros_service clear"), std::string::npos) << warnings[0];
}
