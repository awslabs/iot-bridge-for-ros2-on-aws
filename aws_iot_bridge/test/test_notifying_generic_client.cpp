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
#include <functional>
#include <future>
#include <memory>
#include <thread>

#include "aws_iot_bridge/common/notifying_generic_client.hpp"
#include "rclcpp/rclcpp.hpp"
#include "std_srvs/srv/set_bool.hpp"

using aws_iot_bridge::common::NotifyingGenericClient;
using namespace std::chrono_literals;

class NotifyingGenericClientTest : public ::testing::Test
{
protected:
  NotifyingGenericClientTest()
  {
    server_ = node_->create_service<std_srvs::srv::SetBool>(
      "/notifying_client_test/set",
      [](const std_srvs::srv::SetBool::Request::SharedPtr request,
      std_srvs::srv::SetBool::Response::SharedPtr response) {
        response->success = request->data;
      });
    exec_.add_node(node_);
  }

  bool spin_until(const std::function<bool()> & done, std::chrono::milliseconds budget = 5s)
  {
    const auto end = std::chrono::steady_clock::now() + budget;
    while (std::chrono::steady_clock::now() < end && !done()) {
      exec_.spin_some();
      std::this_thread::sleep_for(1ms);
    }
    return done();
  }

  // Sends a SetBool{true} through \p client.
  rclcpp::GenericClient::FutureAndRequestId send(const rclcpp::GenericClient::SharedPtr & client)
  {
    std_srvs::srv::SetBool::Request request;
    request.data = true;
    return client->async_send_request(&request);
  }

  std::shared_ptr<rclcpp::Node> node_ = std::make_shared<rclcpp::Node>("notifying_client_test");
  rclcpp::Service<std_srvs::srv::SetBool>::SharedPtr server_;
  rclcpp::executors::SingleThreadedExecutor exec_;
};

// The notification comes after the future is complete, on the executor thread,
// once per response.
TEST_F(NotifyingGenericClientTest, ResponseIsAnnouncedWithItsFutureReady)
{
  int notified = 0;
  bool ready_when_notified = false;
  std::thread::id ran_on;
  std::unique_ptr<rclcpp::GenericClient::FutureAndRequestId> call;
  auto client = NotifyingGenericClient::create(
    node_.get(), "/notifying_client_test/set", "std_srvs/srv/SetBool", [&]() {
      ++notified;
      ran_on = std::this_thread::get_id();
      ready_when_notified = call->future.wait_for(0s) == std::future_status::ready;
    });
  ASSERT_TRUE(spin_until([&] {return client->service_is_ready();}));

  call = std::make_unique<rclcpp::GenericClient::FutureAndRequestId>(send(client));
  EXPECT_TRUE(spin_until([&] {return notified > 0;}));
  EXPECT_TRUE(ready_when_notified);
  EXPECT_EQ(ran_on, std::this_thread::get_id());
  spin_until([] {return false;}, 100ms);
  EXPECT_EQ(notified, 1);

  call = std::make_unique<rclcpp::GenericClient::FutureAndRequestId>(send(client));
  EXPECT_TRUE(spin_until([&] {return notified > 1;}));
  EXPECT_EQ(notified, 2);
}
