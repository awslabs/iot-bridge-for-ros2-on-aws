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

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <stdlib.h>

#include <chrono>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "aws_iot_bridge/transport/direct_mqtt_client.hpp"
#include "log_capture.hpp"
#include "aws_iot_bridge/transport/mqtt_client.hpp"
#include "aws_iot_bridge/transport/mqtt_transport.hpp"
#include "aws_iot_bridge/transport/transport_error.hpp"
#include "aws_iot_bridge/transport/transport_factory.hpp"
#include "rclcpp/rclcpp.hpp"
#include "std_msgs/msg/bool.hpp"

using aws_iot_bridge::transport::DirectMqttClient;
using aws_iot_bridge::transport::MqttClient;
using aws_iot_bridge::transport::MqttTransport;
using aws_iot_bridge::transport::Qos;
using aws_iot_bridge::transport::TransportError;
using ::testing::_;
using ::testing::Invoke;
using ::testing::NiceMock;
using ::testing::Return;

namespace
{
class MockMqttClient : public MqttClient
{
public:
  MOCK_METHOD(bool, start, (Events events), (override));
  MOCK_METHOD(void, stop, (), (override));
  MOCK_METHOD(
    bool, publish,
    (const std::string & topic, const std::string & payload, Qos qos, PublishCallback on_done),
    (override));
  MOCK_METHOD(
    bool, subscribe, (const std::string & filter, Qos qos, SubAckCallback on_suback),
    (override));
  MOCK_METHOD(bool, unsubscribe, (const std::string & filter), (override));
};

void ignore_message(const std::string &, const std::string &) {}
}  // namespace

class MqttTransportTest : public ::testing::Test
{
protected:
  void SetUp() override
  {
    node_ = std::make_shared<rclcpp::Node>("connection", "/aws_iot_bridge");
  }
  void TearDown() override
  {
    transport_.reset();
    node_.reset();
  }

  // A transport over a mock client that starts, and keeps every SUBSCRIBE's
  // SUBACK callback in suback_ so a test can answer it.
  MockMqttClient & make()
  {
    auto client = std::make_unique<NiceMock<MockMqttClient>>();
    MockMqttClient & mock = *client;
    ON_CALL(mock, start(_)).WillByDefault(
      Invoke([this](MqttClient::Events events) {
        events_ = std::move(events);
        return true;
      }));
    ON_CALL(mock, publish(_, _, _, _)).WillByDefault(Return(true));
    ON_CALL(mock, unsubscribe(_)).WillByDefault(Return(true));
    ON_CALL(mock, subscribe(_, _, _)).WillByDefault(
      Invoke([this](const std::string & filter, Qos qos, MqttClient::SubAckCallback cb) {
        subscribed_.emplace_back(filter, qos);
        suback_[filter] = std::move(cb);
        return true;
      }));
    transport_ = std::make_unique<MqttTransport>(node_.get(), std::move(client));
    return mock;
  }

  // Answers the SUBSCRIBE for \p filter with reason code \p code.
  void suback(const std::string & filter, int code = 0x01, const std::string & reason = "")
  {
    MqttClient::SubAck ack;
    ack.reason_codes = {code};
    ack.reason = reason;
    suback_.at(filter)(ack);
  }

  // The values published on /aws_iot_bridge/connected, latest last.
  std::vector<bool> connected_values()
  {
    std::vector<bool> values;
    rclcpp::QoS qos(rclcpp::KeepLast(1));
    qos.transient_local().reliable();
    auto sub = node_->create_subscription<std_msgs::msg::Bool>(
      "/aws_iot_bridge/connected", qos,
      [&values](std_msgs::msg::Bool::ConstSharedPtr msg) {values.push_back(msg->data);});
    rclcpp::executors::SingleThreadedExecutor exec;
    exec.add_node(node_);
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (values.empty() && std::chrono::steady_clock::now() < end) {
      exec.spin_some();
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return values;
  }

  rclcpp::Node::SharedPtr node_;
  std::unique_ptr<MqttTransport> transport_;
  MqttClient::Events events_;
  std::vector<std::pair<std::string, Qos>> subscribed_;
  std::map<std::string, MqttClient::SubAckCallback> suback_;
};

// ---- Starting and stopping ----
TEST_F(MqttTransportTest, ClientThatCannotStartIsAnError)
{
  auto client = std::make_unique<NiceMock<MockMqttClient>>();
  EXPECT_CALL(*client, start(_)).WillOnce(Return(false));
  EXPECT_THROW(MqttTransport(node_.get(), std::move(client)), TransportError);
}

TEST_F(MqttTransportTest, StartsDisconnectedAndDestroyingDestroysTheClient)
{
  struct WatchedClient : NiceMock<MockMqttClient>
  {
    explicit WatchedClient(bool & destroyed)
    : destroyed(destroyed) {}
    ~WatchedClient() override {destroyed = true;}
    bool & destroyed;
  };
  bool destroyed = false;
  auto client = std::make_unique<WatchedClient>(destroyed);
  ON_CALL(*client, start(_)).WillByDefault(Return(true));
  transport_ = std::make_unique<MqttTransport>(node_.get(), std::move(client));

  EXPECT_EQ(connected_values(), (std::vector<bool>{false}));
  transport_.reset();
  EXPECT_TRUE(destroyed) << "the client outlived the transport";
}

// ---- Connecting ----
TEST_F(MqttTransportTest, NewSessionSubscribesEveryFilterThenFiresOnConnect)
{
  make();
  transport_->subscribe("a/b", Qos::AtLeastOnce, ignore_message);
  transport_->subscribe("c/+", Qos::AtMostOnce, ignore_message);
  EXPECT_TRUE(subscribed_.empty()) << "subscribed while disconnected";
  std::vector<std::pair<std::string, Qos>> at_connect;
  transport_->on_connect([&]() {at_connect = subscribed_;});

  events_.connected(false);

  EXPECT_EQ(
    subscribed_,
    (std::vector<std::pair<std::string, Qos>>{{"a/b", Qos::AtLeastOnce},
      {"c/+", Qos::AtMostOnce}}));
  EXPECT_EQ(at_connect, subscribed_) << "on_connect ran before the SUBSCRIBEs were sent";
  EXPECT_EQ(connected_values(), (std::vector<bool>{true}));
}

TEST_F(MqttTransportTest, ResumedSessionSubscribesOnlyFiltersAddedWhileOffline)
{
  make();
  transport_->subscribe("a/b", Qos::AtLeastOnce, ignore_message);
  events_.connected(false);
  suback("a/b");
  events_.disconnected("connection reset");
  transport_->subscribe("new/one", Qos::AtLeastOnce, ignore_message);
  subscribed_.clear();

  events_.connected(true);

  EXPECT_EQ(
    subscribed_, (std::vector<std::pair<std::string, Qos>>{{"new/one", Qos::AtLeastOnce}}));
}

TEST_F(MqttTransportTest, FilterThatCannotBeSubmittedAtConnectDoesNotStopTheOthers)
{
  MockMqttClient & mock = make();
  transport_->subscribe("bad", Qos::AtLeastOnce, ignore_message);
  transport_->subscribe("good", Qos::AtLeastOnce, ignore_message);
  EXPECT_CALL(mock, subscribe("bad", _, _)).WillOnce(Return(false));
  EXPECT_CALL(mock, subscribe("good", _, _)).WillOnce(Return(true));
  bool fired = false;
  transport_->on_connect([&]() {fired = true;});

  events_.connected(false);

  EXPECT_TRUE(fired);
}

TEST_F(MqttTransportTest, DisconnectReportsDisconnectedAndUnacksFilters)
{
  make();
  const auto id = transport_->subscribe("a/b", Qos::AtLeastOnce, ignore_message);
  events_.connected(false);
  suback("a/b");
  ASSERT_TRUE(transport_->is_acked(id));

  events_.disconnected("connection reset");

  EXPECT_FALSE(transport_->is_acked(id));
  EXPECT_EQ(connected_values(), (std::vector<bool>{false}));
}

// ---- Subscribing ----
TEST_F(MqttTransportTest, SubscribeWhileConnectedIsSentAtOnceAndAckedByItsSuback)
{
  make();
  events_.connected(false);
  const auto id = transport_->subscribe("a/b", Qos::AtLeastOnce, ignore_message);
  EXPECT_EQ(subscribed_, (std::vector<std::pair<std::string, Qos>>{{"a/b", Qos::AtLeastOnce}}));
  EXPECT_FALSE(transport_->is_acked(id)) << "acked before the SUBACK";

  suback("a/b", 0x01);

  EXPECT_TRUE(transport_->is_acked(id));
}

// AWS IoT refuses a subscription (policy, quota, malformed filter) in the
// SUBACK; it must not count as subscribed.
TEST_F(MqttTransportTest, RefusedSubscriptionIsNotAcked)
{
  make();
  events_.connected(false);
  const auto id = transport_->subscribe("not/allowed", Qos::AtLeastOnce, ignore_message);

  suback("not/allowed", 0x87, "Not authorized");

  EXPECT_FALSE(transport_->is_acked(id));
}

TEST_F(MqttTransportTest, SubscribeWithNoSubackIsNotAcked)
{
  make();
  events_.connected(false);
  const auto id = transport_->subscribe("a/b", Qos::AtLeastOnce, ignore_message);
  MqttClient::SubAck lost;
  lost.error = "connection dropped";

  suback_.at("a/b")(lost);

  EXPECT_FALSE(transport_->is_acked(id));
}

// A resumed session holds only the subscriptions the broker granted: one that
// got no SUBACK, was refused, or could not be submitted is sent again.
TEST_F(MqttTransportTest, FailedSubscribesAreSentAgainOnAResumedSession)
{
  MockMqttClient & mock = make();
  for (const char * filter : {"granted", "lost", "refused", "unsent"}) {
    transport_->subscribe(filter, Qos::AtLeastOnce, ignore_message);
  }
  EXPECT_CALL(mock, subscribe(_, _, _)).WillRepeatedly(::testing::DoDefault());
  EXPECT_CALL(mock, subscribe("unsent", _, _)).WillOnce(Return(false));
  events_.connected(false);
  ::testing::Mock::VerifyAndClearExpectations(&mock);
  suback("granted");
  suback("refused", 0x87);
  MqttClient::SubAck lost;
  lost.error = "connection dropped";
  suback_.at("lost")(lost);
  events_.disconnected("connection reset");
  subscribed_.clear();

  events_.connected(true);

  EXPECT_THAT(
    subscribed_, ::testing::UnorderedElementsAre(
      std::make_pair(std::string("lost"), Qos::AtLeastOnce),
      std::make_pair(std::string("refused"), Qos::AtLeastOnce),
      std::make_pair(std::string("unsent"), Qos::AtLeastOnce)));
}

TEST_F(MqttTransportTest, SubscribeThatCannotBeSubmittedIsAnErrorAndNotRegistered)
{
  MockMqttClient & mock = make();
  events_.connected(false);
  EXPECT_CALL(mock, subscribe("a/b", _, _)).WillOnce(Return(false));

  EXPECT_THROW(transport_->subscribe("a/b", Qos::AtLeastOnce, ignore_message), TransportError);

  // Not registered: the next registration for the filter subscribes again.
  EXPECT_CALL(mock, subscribe("a/b", _, _)).WillOnce(Return(true));
  transport_->subscribe("a/b", Qos::AtLeastOnce, ignore_message);
}

TEST_F(MqttTransportTest, MessagesReachTheMatchingSubscribers)
{
  make();
  std::vector<std::string> got;
  transport_->subscribe(
    "telemetry/+/odom", Qos::AtLeastOnce,
    [&got](const std::string & topic, const std::string & payload) {
      got.push_back(topic + " " + payload);
    });

  events_.message("telemetry/robot-1/odom", "{\"x\":1}");
  events_.message("telemetry/robot-1/other", "ignored");

  EXPECT_EQ(got, (std::vector<std::string>{"telemetry/robot-1/odom {\"x\":1}"}));
}

TEST_F(MqttTransportTest, LastUnsubscribeIsSentWhileConnected)
{
  MockMqttClient & mock = make();
  events_.connected(false);
  const auto first = transport_->subscribe("a/b", Qos::AtLeastOnce, ignore_message);
  const auto second = transport_->subscribe("a/b", Qos::AtLeastOnce, ignore_message);

  EXPECT_CALL(mock, unsubscribe(_)).Times(0);
  transport_->unsubscribe(first);
  ::testing::Mock::VerifyAndClearExpectations(&mock);

  EXPECT_CALL(mock, unsubscribe("a/b")).WillOnce(Return(true));
  transport_->unsubscribe(second);
}

// Best effort: a stale broker subscription only delivers messages nobody is
// registered for, so a failed UNSUBSCRIBE is logged, not thrown.
TEST_F(MqttTransportTest, UnsubscribeThatCannotBeSubmittedIsNotAnError)
{
  MockMqttClient & mock = make();
  events_.connected(false);
  const auto id = transport_->subscribe("a/b", Qos::AtLeastOnce, ignore_message);
  EXPECT_CALL(mock, unsubscribe("a/b")).WillOnce(Return(false));

  EXPECT_NO_THROW(transport_->unsubscribe(id));
  EXPECT_FALSE(transport_->is_acked(id));
}

TEST_F(MqttTransportTest, RemovedConnectCallbackIsNotCalled)
{
  make();
  bool fired = false;
  const auto id = transport_->on_connect([&]() {fired = true;});
  transport_->remove_on_connect(id);

  events_.connected(false);

  EXPECT_FALSE(fired);
}

// The acked callbacks run when a SUBSCRIBE is acknowledged, until removed.
TEST_F(MqttTransportTest, AckedCallbacksRunOnASubackUntilRemoved)
{
  make();
  int kept = 0;
  int removed = 0;
  transport_->on_acked([&]() {++kept;});
  const auto id = transport_->on_acked([&]() {++removed;});
  transport_->subscribe("a/b", Qos::AtLeastOnce, ignore_message);
  events_.connected(false);
  suback("a/b");
  EXPECT_EQ(kept, 1);
  EXPECT_EQ(removed, 1);

  transport_->remove_on_acked(id);
  transport_->subscribe("c/d", Qos::AtLeastOnce, ignore_message);
  events_.connected(false);
  suback("c/d");
  EXPECT_EQ(kept, 2);
  EXPECT_EQ(removed, 1);
}

// ---- Publishing ----
TEST_F(MqttTransportTest, PublishPassesTopicPayloadAndQos)
{
  MockMqttClient & mock = make();
  EXPECT_CALL(mock, publish("telemetry/robot-1/odom", "{\"x\":1}", Qos::AtLeastOnce, _))
  .WillOnce(Return(true));

  transport_->publish("telemetry/robot-1/odom", "{\"x\":1}", Qos::AtLeastOnce);
}

TEST_F(MqttTransportTest, PublishThatCannotBeSubmittedIsAnError)
{
  MockMqttClient & mock = make();
  EXPECT_CALL(mock, publish(_, _, _, _)).WillOnce(Return(false));

  EXPECT_THROW(transport_->publish("t", "p", Qos::AtMostOnce), TransportError);
}

// IoT Core refuses a payload over 128 KB, and drops the connection for a QoS 0
// one, so it is not sent.
TEST_F(MqttTransportTest, PayloadOverTheLimitIsNotSent)
{
  MockMqttClient & mock = make();
  const size_t limit = aws_iot_bridge::transport::Transport::kMaxPayloadBytes;
  EXPECT_CALL(mock, publish("t", _, _, _)).Times(2).WillRepeatedly(Return(true));
  transport_->publish("t", std::string(limit, 'x'), Qos::AtMostOnce);
  transport_->publish("t", std::string(limit, 'x'), Qos::AtLeastOnce);

  for (const Qos qos : {Qos::AtMostOnce, Qos::AtLeastOnce}) {
    try {
      transport_->publish("t", std::string(limit + 1, 'x'), qos);
      FAIL() << "no error for a payload over the limit";
    } catch (const TransportError & e) {
      EXPECT_NE(std::string(e.what()).find("131073 bytes for t"), std::string::npos) << e.what();
    }
  }
}

// What the broker answers to a publish is logged; whatever it is, the
// callback must not throw (it runs on the client's thread).
TEST_F(MqttTransportTest, PublishResultsAreHandled)
{
  MockMqttClient & mock = make();
  MqttClient::PublishCallback on_done;
  EXPECT_CALL(mock, publish(_, _, _, _)).WillOnce(
    [&](const std::string &, const std::string &, Qos, MqttClient::PublishCallback cb) {
      on_done = cb;
      return true;
    });
  transport_->publish("t", "p", Qos::AtLeastOnce);

  ASSERT_TRUE(on_done);
  MqttClient::PublishResult accepted;
  MqttClient::PublishResult refused;
  refused.reason_code = 0x97;
  refused.reason = "Quota exceeded";
  MqttClient::PublishResult failed;
  failed.error = "connection lost";
  for (const auto & result : {accepted, refused, failed}) {
    EXPECT_NO_THROW(on_done(result));
  }
}

// ---- Configuration ----
TEST_F(MqttTransportTest, ConfigDefaults)
{
  const auto config = DirectMqttClient::config_from_parameters(node_.get());
  EXPECT_EQ(config.iot_endpoint, "");
  EXPECT_EQ(config.thing_name, "");
  EXPECT_EQ(config.port, 8883u);
  EXPECT_EQ(config.session_expiry_sec, 3600u);
}

TEST_F(MqttTransportTest, ConfigFromParameters)
{
  auto node = std::make_shared<rclcpp::Node>(
    "configured", rclcpp::NodeOptions().parameter_overrides(
      {{"iot_endpoint", "abc-ats.iot.us-east-1.amazonaws.com"}, {"thing_name", "robot-7"},
        {"certificate_file", "/c.pem"}, {"private_key_file", "/k.pem"},
        {"root_ca_file", "/ca.pem"}, {"port", 443}, {"session_expiry_sec", 0}}));
  const auto config = DirectMqttClient::config_from_parameters(node.get());
  EXPECT_EQ(config.iot_endpoint, "abc-ats.iot.us-east-1.amazonaws.com");
  EXPECT_EQ(config.thing_name, "robot-7");
  EXPECT_EQ(config.certificate_file, "/c.pem");
  EXPECT_EQ(config.private_key_file, "/k.pem");
  EXPECT_EQ(config.root_ca_file, "/ca.pem");
  EXPECT_EQ(config.port, 443u);
  EXPECT_EQ(config.session_expiry_sec, 0u);
}

TEST_F(MqttTransportTest, ConfigRefusesAPortOrSessionExpiryOutOfRange)
{
  const std::vector<std::pair<rclcpp::Parameter, std::string>> cases{
    {{"port", 0}, "port must be 1 to 65535, not 0"},
    {{"port", 65536}, "port must be 1 to 65535, not 65536"},
    {{"port", -1}, "port must be 1 to 65535, not -1"},
    {{"session_expiry_sec", -1}, "session_expiry_sec must be 0 to 4294967295, not -1"},
    {{"session_expiry_sec", int64_t{4294967296}},
      "session_expiry_sec must be 0 to 4294967295, not 4294967296"}};
  for (const auto & [parameter, message] : cases) {
    auto node = std::make_shared<rclcpp::Node>(
      "out_of_range", rclcpp::NodeOptions().parameter_overrides({parameter}));
    try {
      DirectMqttClient::config_from_parameters(node.get());
      FAIL() << "no error for " << message;
    } catch (const TransportError & e) {
      EXPECT_THAT(e.what(), ::testing::HasSubstr(message));
    }
  }
}

TEST_F(MqttTransportTest, ConfigTakesTheLimitsOfPortAndSessionExpiry)
{
  auto node = std::make_shared<rclcpp::Node>(
    "limits", rclcpp::NodeOptions().parameter_overrides(
      {{"port", 65535}, {"session_expiry_sec", int64_t{4294967295}}}));
  const auto config = DirectMqttClient::config_from_parameters(node.get());
  EXPECT_EQ(config.port, 65535u);
  EXPECT_EQ(config.session_expiry_sec, 4294967295u);
}

// A misspelt optional parameter would otherwise keep its default without a word.
TEST_F(MqttTransportTest, CreateWarnsAboutParametersItDoesNotKnow)
{
  auto node = std::make_shared<rclcpp::Node>(
    "connection", "/aws_iot_bridge", rclcpp::NodeOptions().parameter_overrides(
      {{"thing_name", "robot-7"}, {"session_expiry", 0}, {"allowlists_file", "/a.json"},
        {"qos_overrides./aws_iot_bridge/connected.publisher.depth", 1}}));
  log_capture::LogCapture log;
  EXPECT_THROW(aws_iot_bridge::transport::create(node.get()), TransportError);
  EXPECT_EQ(log.count("WARN", "'session_expiry' is not a parameter of the connection node"), 1u);
  EXPECT_EQ(log.count("WARN", "is not a parameter"), 1u);
}

// The parameters are declared by the read, so a node's config is read once.
TEST_F(MqttTransportTest, ConfigIsReadOncePerNode)
{
  DirectMqttClient::config_from_parameters(node_.get());
  EXPECT_THROW(
    DirectMqttClient::config_from_parameters(node_.get()),
    rclcpp::exceptions::ParameterAlreadyDeclaredException);
}

// ---- transport::create() ----
// Greengrass is detected by the IPC socket variable the runtime sets.
class GreengrassEnvironment
{
public:
  explicit GreengrassEnvironment(const char * thing_name)
  {
    setenv("AWS_GG_NUCLEUS_DOMAIN_SOCKET_FILEPATH_FOR_COMPONENT", "/nonexistent/ipc.socket", 1);
    if (thing_name != nullptr) {
      setenv("AWS_IOT_THING_NAME", thing_name, 1);
    }
  }
  ~GreengrassEnvironment()
  {
    unsetenv("AWS_GG_NUCLEUS_DOMAIN_SOCKET_FILEPATH_FOR_COMPONENT");
    unsetenv("AWS_IOT_THING_NAME");
  }
};

TEST_F(MqttTransportTest, CreateUnderGreengrassRequiresTheThingName)
{
  GreengrassEnvironment greengrass(nullptr);
  try {
    aws_iot_bridge::transport::create(node_.get());
    FAIL() << "no error";
  } catch (const TransportError & e) {
    EXPECT_THAT(e.what(), ::testing::HasSubstr("AWS_IOT_THING_NAME"));
  }
}

TEST_F(MqttTransportTest, CreateUnderGreengrassFailsWithoutTheRuntime)
{
  GreengrassEnvironment greengrass("robot-7");
  try {
    aws_iot_bridge::transport::create(node_.get());
    FAIL() << "no error";
  } catch (const TransportError & e) {
    EXPECT_THAT(e.what(), ::testing::HasSubstr("cannot connect to Greengrass IPC"));
  }
}

TEST_F(MqttTransportTest, CreateRequiresAThingName)
{
  try {
    aws_iot_bridge::transport::create(node_.get());
    FAIL() << "no error";
  } catch (const TransportError & e) {
    EXPECT_THAT(e.what(), ::testing::HasSubstr("thing_name"));
  }
}

TEST_F(MqttTransportTest, CreateRequiresEndpointCertificateKeyAndRootCa)
{
  for (const char * missing :
    {"iot_endpoint", "certificate_file", "private_key_file", "root_ca_file"})
  {
    std::vector<rclcpp::Parameter> params{
      {"thing_name", "robot-7"}, {"iot_endpoint", "e"}, {"certificate_file", "c"},
      {"private_key_file", "k"}, {"root_ca_file", "ca"}};
    for (auto & p : params) {
      if (p.get_name() == missing) {
        p = rclcpp::Parameter(missing, "");
      }
    }
    auto node = std::make_shared<rclcpp::Node>(
      "connection", "/aws_iot_bridge", rclcpp::NodeOptions().parameter_overrides(params));
    try {
      aws_iot_bridge::transport::create(node.get());
      FAIL() << "no error without " << missing;
    } catch (const TransportError & e) {
      EXPECT_THAT(e.what(), ::testing::HasSubstr("are required")) << missing;
    }
  }
}

// A publish that fails while offline is not a warning (the disconnect is one);
// one that fails while connected is.
TEST_F(MqttTransportTest, PublishesThatFailWhileOfflineAreNotWarnings)
{
  MockMqttClient & mock = make();
  std::vector<MqttClient::PublishCallback> done;
  EXPECT_CALL(mock, publish(_, _, _, _)).Times(2).WillRepeatedly(
    [&](const std::string &, const std::string &, Qos, MqttClient::PublishCallback cb) {
      done.push_back(cb);
      return true;
    });
  log_capture::LogCapture log;
  MqttClient::PublishResult failed;
  failed.error = "offline queue policy";
  transport_->publish("offline/t", "p", Qos::AtMostOnce);
  done.back()(failed);
  EXPECT_EQ(log.count("WARN", "offline/t"), 0u);

  events_.connected(false);
  transport_->publish("online/t", "p", Qos::AtMostOnce);
  done.back()(failed);
  EXPECT_EQ(log.count("WARN", "PUBLISH online/t did not complete: offline queue policy"), 1u);
}
