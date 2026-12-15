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

#include <memory>
#include <string>

#include "aws_iot_bridge/transport/transport.hpp"
#include "mock_transport.hpp"

using aws_iot_bridge::transport::MockTransport;
using aws_iot_bridge::transport::Qos;
using aws_iot_bridge::transport::Transport;
using ::testing::_;
using ::testing::SaveArg;

// A MockTransport is-a Transport and can be held through the interface.
TEST(TransportContract, MockIsUsableThroughInterface)
{
  auto mock = std::make_shared<MockTransport>();
  Transport::SharedPtr t = mock;
  EXPECT_NE(t, nullptr);
}

TEST(TransportContract, QosEnumValues)
{
  EXPECT_EQ(static_cast<int>(Qos::AtMostOnce), 0);
  EXPECT_EQ(static_cast<int>(Qos::AtLeastOnce), 1);
}

TEST(TransportContract, PublishArgumentsAreObservable)
{
  MockTransport mock;
  std::string topic, payload;
  Qos qos{Qos::AtMostOnce};
  EXPECT_CALL(mock, publish(_, _, _))
  .WillOnce(testing::DoAll(SaveArg<0>(&topic), SaveArg<1>(&payload), SaveArg<2>(&qos)));

  mock.publish("telemetry/robot-1/odom", "{\"x\":1}", Qos::AtLeastOnce);

  EXPECT_EQ(topic, "telemetry/robot-1/odom");
  EXPECT_EQ(payload, "{\"x\":1}");
  EXPECT_EQ(qos, Qos::AtLeastOnce);
}

// subscribe() returns a handle; deliver() reaches the callback; unsubscribe()
// stops delivery.
TEST(TransportContract, SubscribeDeliverUnsubscribe)
{
  MockTransport mock;
  std::string got;
  const auto id = mock.subscribe(
    "telemetry/robot-1/cmd_vel", Qos::AtLeastOnce,
    [&](const std::string &, const std::string & p) {got = p;});
  EXPECT_NE(id, 0u);
  EXPECT_EQ(mock.deliver("telemetry/robot-1/cmd_vel", "{\"x\":0.5}"), 1u);
  EXPECT_EQ(got, "{\"x\":0.5}");

  mock.unsubscribe(id);
  got.clear();
  EXPECT_EQ(mock.deliver("telemetry/robot-1/cmd_vel", "again"), 0u);
  EXPECT_TRUE(got.empty());
}
