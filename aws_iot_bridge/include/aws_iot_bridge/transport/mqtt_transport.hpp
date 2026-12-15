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

#ifndef AWS_IOT_BRIDGE__TRANSPORT__MQTT_TRANSPORT_HPP_
#define AWS_IOT_BRIDGE__TRANSPORT__MQTT_TRANSPORT_HPP_

#include <atomic>
#include <memory>
#include <string>

#include "aws_iot_bridge/transport/connection_status_publisher.hpp"
#include "aws_iot_bridge/transport/subscription_registry.hpp"
#include "aws_iot_bridge/transport/transport.hpp"
#include "rclcpp/rclcpp.hpp"

namespace aws_iot_bridge
{
namespace transport
{

class MqttClient;

/// The transport to AWS IoT Core, over an MqttClient: for direct MQTT
/// DirectMqttClient (the AWS IoT Device SDK's MQTT5 client), under Greengrass
/// GreengrassIpcClient (the runtime's MQTT connection, over IPC); a mock in
/// tests.
///
/// Drives `/aws_iot_bridge/connected` from the client lifecycle. Local registrations
/// and fan-out live in a SubscriptionRegistry; this class only translates
/// registry decisions into SUBSCRIBE/UNSUBSCRIBE requests.
class MqttTransport : public Transport
{
public:
  /// Begin connecting with \p client (non-blocking). \p node hosts the latched
  /// /aws_iot_bridge/connected publisher.
  /// \throws TransportError if the client can't start.
  MqttTransport(rclcpp::Node * node, std::unique_ptr<MqttClient> client);

  ~MqttTransport() override;

  void publish(const std::string & aws_topic, const std::string & payload, Qos qos) override;
  SubscriptionId subscribe(
    const std::string & aws_topic_filter, Qos qos, MessageCallback cb) override;
  void unsubscribe(SubscriptionId id) override;
  bool is_acked(SubscriptionId id) const override;
  SubscriptionId on_connect(ConnectCallback cb) override;
  void remove_on_connect(SubscriptionId id) override;
  SubscriptionId on_acked(AckedCallback cb) override;
  void remove_on_acked(SubscriptionId id) override;

private:
  void send_subscribe(const std::string & filter, Qos qos);
  void send_unsubscribe(const std::string & filter);

  ConnectionStatusPublisher status_;
  std::atomic<bool> online_{false};  ///< connected, as last told by the client
  SubscriptionRegistry registry_;
  std::unique_ptr<MqttClient> client_;
};

}  // namespace transport
}  // namespace aws_iot_bridge

#endif  // AWS_IOT_BRIDGE__TRANSPORT__MQTT_TRANSPORT_HPP_
