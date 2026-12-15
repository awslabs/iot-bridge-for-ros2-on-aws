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

#ifndef AWS_IOT_BRIDGE__TRANSPORT__DIRECT_MQTT_CLIENT_HPP_
#define AWS_IOT_BRIDGE__TRANSPORT__DIRECT_MQTT_CLIENT_HPP_

#include <cstdint>
#include <memory>
#include <string>

#include "aws/crt/Api.h"
#include "aws_iot_bridge/transport/mqtt_client.hpp"
#include "rclcpp/rclcpp.hpp"

namespace Aws
{
namespace Crt
{
namespace Mqtt5
{
class Mqtt5Client;
}  // namespace Mqtt5
}  // namespace Crt
namespace Iot
{
class Mqtt5ClientBuilder;
}  // namespace Iot
}  // namespace Aws

namespace aws_iot_bridge
{
namespace transport
{

/// MqttClient over the AWS IoT Device SDK for C++ v2 MQTT5 client: X.509 mTLS
/// to the configured endpoint, client ID = thing name, persistent session when
/// `session_expiry_sec` is non-zero. Used when not under Greengrass.
///
/// Holds the SDK runtime's ApiHandle, of which a process may have only one at a
/// time: transport::create() makes one MqttClient per process.
class DirectMqttClient : public MqttClient
{
public:
  /// Connection parameters, read from the connection node's ROS params.
  struct Config
  {
    std::string iot_endpoint;
    std::string thing_name;
    std::string certificate_file;
    std::string private_key_file;
    std::string root_ca_file;
    uint32_t port = 8883;        ///< ATS MQTT over TLS

    /// MQTT5 session expiry (s). Non-zero = persistent session: broker keeps
    /// subscriptions + queues QoS1 while offline, so a resumed session
    /// resubscribes only the filters it may not hold (see
    /// SubscriptionRegistry::connection_up). 0 = clean session every connect.
    uint32_t session_expiry_sec = 3600;
  };

  /// Read Config from ROS params on \p node, declaring them if absent.
  static Config config_from_parameters(rclcpp::Node * node);

  /// Loads the certificate and key (transport::create() has checked that they
  /// are configured). \throws TransportError if they cannot be loaded.
  explicit DirectMqttClient(const Config & config);
  ~DirectMqttClient() override;

  bool start(Events events) override;
  void stop() override;
  bool publish(
    const std::string & topic, const std::string & payload, Qos qos,
    PublishCallback on_done) override;
  bool subscribe(const std::string & filter, Qos qos, SubAckCallback on_suback) override;
  bool unsubscribe(const std::string & filter) override;

private:
  Aws::Crt::ApiHandle api_;  // first: outlives the SDK objects below
  std::shared_ptr<Aws::Iot::Mqtt5ClientBuilder> builder_;
  std::shared_ptr<Aws::Crt::Mqtt5::Mqtt5Client> client_;
};

}  // namespace transport
}  // namespace aws_iot_bridge

#endif  // AWS_IOT_BRIDGE__TRANSPORT__DIRECT_MQTT_CLIENT_HPP_
