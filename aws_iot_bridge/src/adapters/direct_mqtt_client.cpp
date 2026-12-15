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

#include "aws_iot_bridge/transport/direct_mqtt_client.hpp"

#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <utility>

#include "aws_iot_bridge/common/parameter_descriptors.hpp"
#include "aws_iot_bridge/transport/transport_error.hpp"
#include "aws/common/error.h"
#include "aws/crt/mqtt/Mqtt5Client.h"
#include "aws/crt/mqtt/Mqtt5Packets.h"
#include "aws/iot/Mqtt5Client.h"

namespace aws_iot_bridge
{
namespace transport
{

namespace
{

Aws::Crt::Mqtt5::QOS to_sdk_qos(Qos qos)
{
  return qos == Qos::AtLeastOnce ?
         Aws::Crt::Mqtt5::QOS::AWS_MQTT5_QOS_AT_LEAST_ONCE :
         Aws::Crt::Mqtt5::QOS::AWS_MQTT5_QOS_AT_MOST_ONCE;
}

}  // namespace

DirectMqttClient::Config DirectMqttClient::config_from_parameters(rclcpp::Node * node)
{
  using common::read_at_start;
  Config c;
  c.iot_endpoint = node->declare_parameter<std::string>(
    "iot_endpoint", "", read_at_start("the AWS IoT data endpoint (iot:Data-ATS)"));
  c.thing_name = node->declare_parameter<std::string>(
    "thing_name", "", read_at_start("the thing name, also the MQTT client ID"));
  c.certificate_file = node->declare_parameter<std::string>(
    "certificate_file", "", read_at_start("the thing's certificate (PEM)"));
  c.private_key_file = node->declare_parameter<std::string>(
    "private_key_file", "", read_at_start("the certificate's private key (PEM)"));
  c.root_ca_file = node->declare_parameter<std::string>(
    "root_ca_file", "", read_at_start("the root CA to verify AWS IoT with (PEM)"));
  const int64_t port = node->declare_parameter<int64_t>(
    "port", 8883, read_at_start("the MQTT port"));
  if (port < 1 || port > 65535) {
    throw TransportError(
            "direct MQTT transport: port must be 1 to 65535, not " + std::to_string(port));
  }
  c.port = static_cast<uint32_t>(port);
  const int64_t session_expiry_sec = node->declare_parameter<int64_t>(
    "session_expiry_sec", 3600,
    read_at_start("the MQTT 5 persistent session's expiry in seconds; 0 for a clean session"));
  if (session_expiry_sec < 0 || session_expiry_sec > std::numeric_limits<uint32_t>::max()) {
    throw TransportError(
            "direct MQTT transport: session_expiry_sec must be 0 to 4294967295, not " +
            std::to_string(session_expiry_sec));
  }
  c.session_expiry_sec = static_cast<uint32_t>(session_expiry_sec);
  return c;
}

DirectMqttClient::DirectMqttClient(const Config & config)
{
  builder_ = std::shared_ptr<Aws::Iot::Mqtt5ClientBuilder>(
    Aws::Iot::Mqtt5ClientBuilder::CreateMqtt5ClientBuilderWithMtlsFromPath(
      Aws::Crt::String(config.iot_endpoint.c_str()),
      config.certificate_file.c_str(),
      config.private_key_file.c_str()));
  if (!builder_) {
    throw TransportError(
            "direct MQTT transport: cannot load the certificate or private key (" +
            std::string(aws_error_debug_str(aws_last_error())) + ")");
  }

  builder_->WithCertificateAuthority(config.root_ca_file.c_str());
  builder_->WithPort(config.port);

  // Persistent session when an expiry is configured (REJOIN_POST_SUCCESS: the
  // first connect of a process is clean, reconnects rejoin); else clean.
  builder_->WithSessionBehavior(
    config.session_expiry_sec > 0 ? AWS_MQTT5_CSBT_REJOIN_POST_SUCCESS : AWS_MQTT5_CSBT_CLEAN);

  auto connect = std::make_shared<Aws::Crt::Mqtt5::ConnectPacket>(Aws::Crt::ApiAllocator());
  // Client ID = thing name (AWS IoT policies conventionally scope iot:Connect to it).
  if (!config.thing_name.empty()) {
    connect->WithClientId(Aws::Crt::String(config.thing_name.c_str()));
  }
  // The expiry on CONNECT is what makes the server retain the session.
  connect->WithSessionExpiryIntervalSec(config.session_expiry_sec);
  builder_->WithConnectOptions(connect);
}

DirectMqttClient::~DirectMqttClient()
{
  stop();
}

bool DirectMqttClient::start(Events events)
{
  builder_->WithClientConnectionSuccessCallback(
    [connected = events.connected](const Aws::Crt::Mqtt5::OnConnectionSuccessEventData & e) {
      connected(e.connAckPacket != nullptr && e.connAckPacket->getSessionPresent());
    });
  builder_->WithClientDisconnectionCallback(
    [disconnected = events.disconnected](const Aws::Crt::Mqtt5::OnDisconnectionEventData & e) {
      disconnected(aws_error_debug_str(e.errorCode));
    });
  builder_->WithPublishReceivedCallback(
    [message = events.message](const Aws::Crt::Mqtt5::PublishReceivedEventData & e) {
      if (!e.publishPacket) {
        return;
      }
      const auto & topic = e.publishPacket->getTopic();
      const auto & payload = e.publishPacket->getPayload();
      message(
        std::string(topic.c_str(), topic.size()),
        std::string(reinterpret_cast<const char *>(payload.ptr), payload.len));
    });

  client_ = builder_->Build();
  return client_ && client_->Start();
}

void DirectMqttClient::stop()
{
  if (client_) {
    client_->Stop();
  }
}

bool DirectMqttClient::publish(
  const std::string & topic, const std::string & payload, Qos qos, PublishCallback on_done)
{
  Aws::Crt::ByteCursor pc = Aws::Crt::ByteCursorFromArray(
    reinterpret_cast<const uint8_t *>(payload.data()), payload.size());
  auto packet = std::make_shared<Aws::Crt::Mqtt5::PublishPacket>(
    Aws::Crt::String(topic.c_str()), pc, to_sdk_qos(qos), Aws::Crt::ApiAllocator());
  return client_->Publish(
    packet,
    [on_done](int error, std::shared_ptr<Aws::Crt::Mqtt5::PublishResult> result) {
      if (!on_done) {
        return;
      }
      PublishResult done;
      if (error != 0) {
        done.error = aws_error_debug_str(error);
      } else if (result && result->getAck()) {
        const auto ack = std::static_pointer_cast<Aws::Crt::Mqtt5::PubAckPacket>(result->getAck());
        done.reason_code = static_cast<int>(ack->getReasonCode());
        const auto & why = ack->getReasonString();
        if (why.has_value()) {
          done.reason = why->c_str();
        }
      }
      on_done(done);
    });
}

bool DirectMqttClient::subscribe(const std::string & filter, Qos qos, SubAckCallback on_suback)
{
  Aws::Crt::Mqtt5::Subscription sub(
    Aws::Crt::String(filter.c_str()), to_sdk_qos(qos), Aws::Crt::ApiAllocator());
  auto packet = std::make_shared<Aws::Crt::Mqtt5::SubscribePacket>(Aws::Crt::ApiAllocator());
  packet->WithSubscription(std::move(sub));
  return client_->Subscribe(
    packet,
    [on_suback](int error, std::shared_ptr<Aws::Crt::Mqtt5::SubAckPacket> packet) {
      SubAck suback;
      if (error != 0) {
        suback.error = aws_error_debug_str(error);
      } else if (!packet) {
        suback.error = "no SUBACK packet";
      } else {
        for (const auto code : packet->getReasonCodes()) {
          suback.reason_codes.push_back(static_cast<int>(code));
        }
        const auto & why = packet->getReasonString();
        if (why.has_value()) {
          suback.reason = why->c_str();
        }
      }
      on_suback(suback);
    });
}

bool DirectMqttClient::unsubscribe(const std::string & filter)
{
  auto packet = std::make_shared<Aws::Crt::Mqtt5::UnsubscribePacket>(Aws::Crt::ApiAllocator());
  packet->WithTopicFilter(Aws::Crt::String(filter.c_str()));
  return client_->Unsubscribe(packet);
}

}  // namespace transport
}  // namespace aws_iot_bridge
