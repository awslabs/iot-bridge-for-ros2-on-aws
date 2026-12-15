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
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "aws_iot_bridge/topics_bridge_node.hpp"
#include "aws_iot_bridge/common/json_util.hpp"
#include "aws_iot_bridge/common/message_codec.hpp"
#include "config_test_helpers.hpp"
#include "log_capture.hpp"
#include "mock_transport.hpp"
#include "passthrough_codec.hpp"
#include "rclcpp/rclcpp.hpp"
#include "std_msgs/msg/int32.hpp"
#include "std_msgs/msg/string.hpp"

using aws_iot_bridge::TopicsBridgeNode;
using aws_iot_bridge::common::PassthroughCodec;
using aws_iot_bridge::transport::MockTransport;
using aws_iot_bridge::transport::Qos;
using ::testing::_;
using ::testing::Invoke;
using ::testing::NiceMock;
using namespace std::chrono_literals;

namespace
{
class ThrowingCodec : public aws_iot_bridge::common::MessageCodec
{
public:
  std::atomic<int> encodes{0};
  std::atomic<int> decodes{0};
  std::string encode(const std::string &, const rclcpp::SerializedMessage &) override
  {
    ++encodes;
    throw std::runtime_error("cannot encode");
  }
  rclcpp::SerializedMessage decode(const std::string &, const std::string &) override
  {
    ++decodes;
    throw std::runtime_error("cannot decode");
  }
};

// A bridge on a mock transport, spun together with a node that plays the
// robot's other nodes (the mappings' ROS peers). Records what the bridge
// publishes under "out/". The bridge is made by start(), once the test has
// set up the peers it wants there from the start.
struct Rig
{
  std::shared_ptr<NiceMock<MockTransport>> mock = std::make_shared<NiceMock<MockTransport>>();
  std::mutex mutex;
  std::atomic<int> sent{0};
  std::string last_topic;
  Qos last_qos{Qos::AtMostOnce};
  std::shared_ptr<rclcpp::Node> peers = std::make_shared<rclcpp::Node>("peers");
  std::shared_ptr<TopicsBridgeNode> node;
  rclcpp::executors::SingleThreadedExecutor exec;
  std::vector<std::shared_ptr<void>> keep;
  std::vector<std::shared_ptr<rclcpp::Context>> contexts;

  aws_iot_bridge::common::MessageCodec::SharedPtr codec;

  explicit Rig(aws_iot_bridge::common::MessageCodec::SharedPtr with_codec = nullptr)
  : codec(std::move(with_codec))
  {
    ON_CALL(*mock, publish(_, _, _)).WillByDefault(
      Invoke([this](const std::string & t, const std::string &, Qos q) {
        std::lock_guard<std::mutex> lock(mutex);
        if (t.rfind("out/", 0) == 0) {
          last_topic = t;
          last_qos = q;
          ++sent;
        }
      }));
    exec.add_node(peers);
  }

  // Starts the bridge with \p allowlist (a JSON array, as text) as its topics
  // allowlist.
  void start(const std::string & allowlist)
  {
    node = std::make_shared<TopicsBridgeNode>(
      mock, codec, "robot-7",
      config_test::allowlists("topics", R"({"allowlist":)" + allowlist + "}"));
    exec.add_node(node);
  }

  ~Rig()
  {
    keep.clear();
    for (const auto & context : contexts) {
      context->shutdown("test over");
    }
  }

  template<typename Msg = std_msgs::msg::String>
  typename rclcpp::Publisher<Msg>::SharedPtr publisher(
    const std::string & topic, const std::shared_ptr<rclcpp::Node> & on = nullptr,
    const rclcpp::QoS & qos = rclcpp::QoS(10))
  {
    return (on ? on : peers)->create_publisher<Msg>(topic, qos);
  }

  // A node in a context of its own, so with its own DDS participant: like a
  // node in another process (one participant takes only one type per topic).
  std::shared_ptr<rclcpp::Node> other_process()
  {
    auto context = std::make_shared<rclcpp::Context>();
    context->init(0, nullptr);
    contexts.push_back(context);
    return std::make_shared<rclcpp::Node>("other", rclcpp::NodeOptions().context(context));
  }

  // A subscription that records the data of what it receives.
  void subscriber(const std::string & topic, std::vector<std::string> * got = nullptr)
  {
    keep.push_back(
      peers->create_subscription<std_msgs::msg::String>(
        topic, rclcpp::QoS(10).reliable(),
        [got, this](const std_msgs::msg::String & m) {
          std::lock_guard<std::mutex> lock(mutex);
          if (got != nullptr) {
            got->push_back(m.data);
          }
        }));
  }

  bool spin_until(const std::function<bool()> & done, std::chrono::milliseconds budget = 5s)
  {
    const auto end = std::chrono::steady_clock::now() + budget;
    while (!done() && std::chrono::steady_clock::now() < end) {
      exec.spin_some();
      std::this_thread::sleep_for(2ms);
    }
    return done();
  }

  // Spins for \p d regardless.
  void spin_for(std::chrono::milliseconds d)
  {
    spin_until([] {return false;}, d);
  }

  // The ROS graph has \p n publishers / a subscriber on \p topic.
  bool sees_publisher(const std::string & topic, size_t n = 1)
  {
    return spin_until([&]() {return peers->get_publishers_info_by_topic(topic).size() == n;});
  }
  bool sees_subscriber(const std::string & topic)
  {
    return spin_until([&]() {return !peers->get_subscriptions_info_by_topic(topic).empty();});
  }

  // Publishes on \p pub until \p done or the budget runs out.
  template<typename Pub>
  bool publish_until(
    const Pub & pub, const std::function<bool()> & done, std::chrono::milliseconds budget = 5s)
  {
    return spin_until(
      [&]() {
        pub->publish(typename Pub::element_type::ROSMessageType());
        return done();
      }, budget);
  }
};

}  // namespace

// From ROS: a ROS message on the mapped topic -> transport publish() to the
// mapped IoT topic with the mapped QoS. The type is the publisher's.
TEST(TopicsBridgeTest, FromRosPublishesToIotWithTopicAndQos)
{
  Rig rig(std::make_shared<PassthroughCodec>());
  auto pub = rig.publisher("/chatter");
  ASSERT_TRUE(rig.sees_publisher("/chatter"));

  rig.start(
    R"([
    {"from_ros_topic":"/chatter","iot_topic":"out/{thing}/chatter","qos":1}
  ])");

  EXPECT_TRUE(rig.publish_until(pub, [&]() {return rig.sent > 0;}));
  EXPECT_EQ(rig.last_topic, "out/robot-7/chatter");
  EXPECT_EQ(rig.last_qos, Qos::AtLeastOnce);
}

// To ROS: a to_ros_topic mapping subscribes on the transport once the topic
// has a subscriber to take its type from.
TEST(TopicsBridgeTest, ToRosSubscribesOnTransport)
{
  Rig rig(std::make_shared<PassthroughCodec>());
  rig.subscriber("/cmd_vel");
  ASSERT_TRUE(rig.sees_subscriber("/cmd_vel"));

  rig.start(
    R"([
    {"to_ros_topic":"/cmd_vel","iot_topic_filter":"telemetry/{thing}/cmd_vel"}
  ])");

  EXPECT_EQ(rig.mock->subscription_count("telemetry/robot-7/cmd_vel"), 1u);
}

// Destroying the node removes every transport subscription it made.
TEST(TopicsBridgeTest, DestructorRemovesAllSubscriptions)
{
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  auto peers = std::make_shared<rclcpp::Node>("peers");
  auto listener_a = peers->create_subscription<std_msgs::msg::String>(
    "/a", 10, [](const std_msgs::msg::String &) {});
  auto listener_b = peers->create_subscription<std_msgs::msg::String>(
    "/b", 10, [](const std_msgs::msg::String &) {});
  for (int i = 0; i < 500 && (peers->get_subscriptions_info_by_topic("/a").empty() ||
    peers->get_subscriptions_info_by_topic("/b").empty()); ++i)
  {
    std::this_thread::sleep_for(2ms);
  }
  {
    auto node = std::make_shared<TopicsBridgeNode>(
      mock, std::make_shared<PassthroughCodec>(), "r1",
      config_test::allowlists(
        "topics", R"({"allowlist":[{"to_ros_topic":"/a","iot_topic_filter":"t/a"},)"
        R"({"to_ros_topic":"/b","iot_topic_filter":"t/b"}]})"));
    EXPECT_EQ(mock->subscription_count("t/a"), 1u);
    EXPECT_EQ(mock->subscription_count("t/b"), 1u);
  }
  EXPECT_EQ(mock->total_subscriptions(), 0u);
}

// A malformed entry is skipped; the rest of the allowlist applies.
TEST(TopicsBridgeTest, MalformedEntriesDoNotStopTheAllowlist)
{
  Rig rig(std::make_shared<PassthroughCodec>());
  rig.subscriber("/b");
  ASSERT_TRUE(rig.sees_subscriber("/b"));

  rig.start(
    R"(["/odom",{"from_ros_topic":"/a","iot_topic":"t/a","qos":"1"},
    {"to_ros_topic":"/b","iot_topic_filter":"t/b"}])");
  EXPECT_EQ(rig.mock->subscription_count("t/b"), 1u);
  EXPECT_EQ(rig.mock->total_subscriptions(), 1u);  // nothing for the malformed entries
}

// A mapping whose publisher is not there yet is not active; it becomes active
// once the publisher appears.
TEST(TopicsBridgeTest, FromRosMappingWaitsForItsPublisher)
{
  Rig rig(std::make_shared<PassthroughCodec>());
  auto early = rig.publisher("/early");
  ASSERT_TRUE(rig.sees_publisher("/early"));

  rig.start(
    R"([
      {"from_ros_topic":"/early","iot_topic":"out/early"},
      {"from_ros_topic":"/late","iot_topic":"out/late"}
    ])");
  EXPECT_TRUE(rig.publish_until(early, [&]() {return rig.last_topic == "out/early";}));
  EXPECT_TRUE(rig.node->get_subscriptions_info_by_topic("/late").empty());

  auto late = rig.publisher("/late");
  const int before = rig.sent;
  EXPECT_TRUE(rig.publish_until(late, [&]() {return rig.last_topic == "out/late";}));
  EXPECT_GT(rig.sent, before);
}

TEST(TopicsBridgeTest, ToRosMappingWaitsForItsSubscriber)
{
  Rig rig;  // the production JSON codec
  rig.start(
    R"([{"to_ros_topic":"/later","iot_topic_filter":"in/later"}])");
  EXPECT_EQ(rig.mock->subscription_count("in/later"), 0u);

  std::vector<std::string> got;
  rig.subscriber("/later", &got);
  ASSERT_TRUE(rig.spin_until([&]() {return rig.mock->subscription_count("in/later") == 1;}));

  // The publisher must match the subscriber before a message gets through.
  ASSERT_TRUE(
    rig.spin_until([&]() {return !rig.node->get_publishers_info_by_topic("/later").empty();}));
  rig.spin_for(200ms);
  rig.mock->deliver("in/later", R"({"data":"hello"})");
  EXPECT_TRUE(
    rig.spin_until(
      [&]() {
        std::lock_guard<std::mutex> lock(rig.mutex);
        return !got.empty();
      }));
}

// A cloud message that does not fit the topic's type is dropped, not published
// with its values altered; the next one that fits goes through.
TEST(TopicsBridgeTest, ToRosMessageThatDoesNotFitItsTypeIsDropped)
{
  Rig rig;  // the production JSON codec
  std::vector<std::string> got;
  rig.subscriber("/typed", &got);
  ASSERT_TRUE(rig.sees_subscriber("/typed"));
  rig.start(
    R"([{"to_ros_topic":"/typed","iot_topic_filter":"in/typed"}])");
  ASSERT_TRUE(
    rig.spin_until([&]() {return !rig.node->get_publishers_info_by_topic("/typed").empty();}));
  rig.spin_for(200ms);  // the publisher must match the subscriber

  rig.mock->deliver("in/typed", R"({"data":5})");  // a string field
  rig.mock->deliver("in/typed", R"({"dta":"typo"})");
  rig.mock->deliver("in/typed", R"({"data":"fits"})");
  ASSERT_TRUE(
    rig.spin_until(
      [&]() {
        std::lock_guard<std::mutex> lock(rig.mutex);
        return !got.empty();
      }));
  rig.spin_for(100ms);
  std::lock_guard<std::mutex> lock(rig.mutex);
  EXPECT_EQ(got, (std::vector<std::string>{"fits"}));
}

// Publishers of one topic that disagree on its type leave the mapping
// inactive; it is retried, so it becomes active when they agree.
TEST(TopicsBridgeTest, PeersThatDisagreeOnTheTypeLeaveTheMappingInactive)
{
  Rig rig(std::make_shared<PassthroughCodec>());
  auto as_string = rig.publisher("/clash");
  auto other = rig.other_process();
  auto as_int = rig.publisher<std_msgs::msg::Int32>("/clash", other);
  ASSERT_TRUE(rig.sees_publisher("/clash", 2));

  rig.start(
    R"([{"from_ros_topic":"/clash","iot_topic":"out/clash"}])");
  rig.spin_for(1200ms);  // two retries
  as_string->publish(std_msgs::msg::String());
  rig.spin_for(100ms);
  EXPECT_EQ(rig.sent, 0);
  EXPECT_TRUE(rig.node->get_subscriptions_info_by_topic("/clash").empty());

  as_int.reset();
  EXPECT_TRUE(rig.publish_until(as_string, [&]() {return rig.sent > 0;}));
}

// A mapping whose endpoints cannot be made (here the transport refuses the
// subscription) is reported and left inactive; it is tried again.
TEST(TopicsBridgeTest, MappingThatCannotBeActivatedIsReportedAndTriedAgain)
{
  Rig rig(std::make_shared<PassthroughCodec>());
  std::vector<std::string> got;
  rig.subscriber("/down", &got);
  ASSERT_TRUE(rig.sees_subscriber("/down"));
  rig.mock->fail_subscribes(true);
  log_capture::LogCapture logs;
  rig.start(R"([{"to_ros_topic":"/down","iot_topic_filter":"in/x"}])");
  rig.spin_for(300ms);
  EXPECT_EQ(logs.count("WARN", "to_ros_topic /down: cannot use type std_msgs/msg/String"), 1u);
  EXPECT_EQ(rig.mock->deliver("in/x", "{}"), 0u);

  // Inactive mappings are retried when the ROS graph changes: a second subscriber changes it.
  rig.mock->fail_subscribes(false);
  rig.subscriber("/down");
  EXPECT_TRUE(rig.spin_until([&]() {return rig.mock->has_subscription("in/x");}));
}

// A message the codec cannot convert is dropped; the bridge keeps running.
TEST(TopicsBridgeTest, MessagesTheCodecCannotConvertAreDropped)
{
  auto codec = std::make_shared<ThrowingCodec>();
  Rig rig(codec);
  auto up = rig.publisher("/up");
  rig.subscriber("/down");
  ASSERT_TRUE(rig.sees_publisher("/up"));
  ASSERT_TRUE(rig.sees_subscriber("/down"));
  rig.start(
    R"([
      {"from_ros_topic":"/up","iot_topic":"out/x"},
      {"to_ros_topic":"/down","iot_topic_filter":"in/x"}
    ])");

  EXPECT_TRUE(rig.publish_until(up, [&]() {return codec->encodes > 0;}));
  EXPECT_EQ(rig.sent, 0);
  EXPECT_EQ(rig.mock->deliver("in/x", "{}"), 1u);
  EXPECT_EQ(codec->decodes, 1);
}

// throttle_hz drops what comes sooner than 1/throttle_hz after the last sent.
TEST(TopicsBridgeTest, ThrottledFromRosDropsMessagesInBetween)
{
  Rig rig(std::make_shared<PassthroughCodec>());
  auto fast = rig.publisher("/fast");
  ASSERT_TRUE(rig.sees_publisher("/fast"));
  rig.start(
    R"([{"from_ros_topic":"/fast","iot_topic":"out/x","throttle_hz":0.01}])");

  ASSERT_TRUE(rig.publish_until(fast, [&]() {return rig.sent > 0;}));
  rig.publish_until(fast, [] {return false;}, 200ms);
  EXPECT_EQ(rig.sent, 1);
}

// Without throttle_hz a row from ROS is throttled to 1 Hz.
TEST(TopicsBridgeTest, FromRosIsThrottledToOneHertzByDefault)
{
  Rig rig(std::make_shared<PassthroughCodec>());
  auto fast = rig.publisher("/fast");
  ASSERT_TRUE(rig.sees_publisher("/fast"));
  rig.start(
    R"([{"from_ros_topic":"/fast","iot_topic":"out/x"}])");

  ASSERT_TRUE(rig.publish_until(fast, [&]() {return rig.sent > 0;}));
  rig.publish_until(fast, [] {return false;}, 300ms);
  EXPECT_EQ(rig.sent, 1);
}

// The MQTT qos does not change the ROS QoS: a row from ROS with qos 1 still
// receives from a best-effort publisher (sensor data).
TEST(TopicsBridgeTest, FromRosReceivesFromABestEffortPublisherWhateverItsQos)
{
  Rig rig(std::make_shared<PassthroughCodec>());
  auto scan = rig.publisher("/scan", nullptr, rclcpp::SensorDataQoS());
  ASSERT_TRUE(rig.sees_publisher("/scan"));
  rig.start(
    R"([{"from_ros_topic":"/scan","iot_topic":"out/scan","qos":1}])");

  EXPECT_TRUE(rig.publish_until(scan, [&]() {return rig.sent > 0;}));
  EXPECT_EQ(rig.last_qos, Qos::AtLeastOnce);
}

// ... and a row to ROS with qos 0 still reaches a reliable subscriber.
TEST(TopicsBridgeTest, ToRosReachesAReliableSubscriberWhateverItsQos)
{
  Rig rig;  // the production JSON codec
  std::vector<std::string> got;
  rig.subscriber("/goal", &got);  // reliable
  ASSERT_TRUE(rig.sees_subscriber("/goal"));
  rig.start(
    R"([{"to_ros_topic":"/goal","iot_topic_filter":"in/goal","qos":0}])");
  ASSERT_EQ(rig.mock->subscription_count("in/goal"), 1u);
  ASSERT_TRUE(
    rig.spin_until([&]() {return !rig.node->get_publishers_info_by_topic("/goal").empty();}));
  rig.spin_for(200ms);  // the publisher must match the subscriber

  rig.mock->deliver("in/goal", R"({"data":"go"})");
  EXPECT_TRUE(
    rig.spin_until(
      [&]() {
        std::lock_guard<std::mutex> lock(rig.mutex);
        return !got.empty();
      }));
}

// A latched topic (all publishers transient local) is subscribed so that the
// message published before the row existed is received too.
TEST(TopicsBridgeTest, FromRosGetsTheMessageALatchedPublisherAlreadySent)
{
  Rig rig(std::make_shared<PassthroughCodec>());
  auto latched = rig.publisher(
    "/map_like", nullptr, rclcpp::QoS(1).reliable().transient_local());
  latched->publish(std_msgs::msg::String());
  ASSERT_TRUE(rig.sees_publisher("/map_like"));

  rig.start(
    R"([{"from_ros_topic":"/map_like","iot_topic":"out/map"}])");
  EXPECT_TRUE(rig.spin_until([&]() {return rig.sent > 0;}));
  EXPECT_EQ(rig.last_topic, "out/map");
}

// A topic with a volatile publisher too is subscribed volatile (a
// transient-local subscription would not connect to that publisher).
TEST(TopicsBridgeTest, FromRosWithAVolatilePublisherToo)
{
  Rig rig(std::make_shared<PassthroughCodec>());
  auto latched = rig.publisher(
    "/mixed", nullptr, rclcpp::QoS(1).reliable().transient_local());
  auto other = rig.other_process();
  auto plain = rig.publisher("/mixed", other);
  ASSERT_TRUE(rig.sees_publisher("/mixed", 2));

  rig.start(
    R"([{"from_ros_topic":"/mixed","iot_topic":"out/mixed"}])");
  EXPECT_TRUE(rig.publish_until(plain, [&]() {return rig.sent > 0;}));
}

// The node's allowlists_file parameter: its "topics" section is the allowlist;
// the other sections are not the topics bridge's.
TEST(TopicsBridgeTest, TheAllowlistsFilesTopicsSectionIsTheAllowlist)
{
  const std::string path =
    "/tmp/aws_iot_bridge_topics_allowlists_" + std::to_string(::getpid()) + ".json";
  std::ofstream(path) <<
    R"({"topics":{"allowlist":[{"from_ros_topic":"/odom","iot_topic":"t/{thing}/odom"}]},)"
    R"("services":{"allowlist":[]}})";
  log_capture::LogCapture logs;
  auto mock = std::make_shared<NiceMock<MockTransport>>();
  auto node = std::make_shared<TopicsBridgeNode>(
    mock, std::make_shared<PassthroughCodec>(), "robot-7",
    rclcpp::NodeOptions().parameter_overrides({{"allowlists_file", path}}));
  std::remove(path.c_str());
  EXPECT_EQ(logs.count("INFO", "topics_bridge: 1 mapping(s) configured"), 1u);
}
