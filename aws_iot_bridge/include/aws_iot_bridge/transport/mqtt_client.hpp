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

#ifndef AWS_IOT_BRIDGE__TRANSPORT__MQTT_CLIENT_HPP_
#define AWS_IOT_BRIDGE__TRANSPORT__MQTT_CLIENT_HPP_

#include <functional>
#include <string>
#include <vector>

#include "aws_iot_bridge/transport/transport.hpp"

namespace aws_iot_bridge
{
namespace transport
{

/// The MQTT client that MqttTransport drives: for direct MQTT the AWS IoT Device
/// SDK's MQTT5 client (DirectMqttClient), under Greengrass the runtime's connection
/// over IPC (GreengrassIpcClient); a mock in tests. Every callback runs on the
/// client's own thread.
class MqttClient
{
public:
  /// The broker's answer to a SUBSCRIBE.
  struct SubAck
  {
    std::string error;              ///< non-empty: no answer (e.g. the connection dropped first)
    std::vector<int> reason_codes;  ///< one per filter; 0x80 or more = refused
    std::string reason;             ///< the broker's reason string, if it sent one
  };
  using SubAckCallback = std::function<void (const SubAck & suback)>;

  /// How a PUBLISH ended: once the client has sent it (QoS 0) or the broker
  /// has answered it (QoS 1).
  struct PublishResult
  {
    std::string error;  ///< non-empty: not sent, or no answer (e.g. the connection dropped)
    int reason_code = 0;  ///< the PUBACK's (QoS 1); 0x80 or more = refused
    std::string reason;  ///< the broker's reason string, if it sent one
  };
  using PublishCallback = std::function<void (const PublishResult & result)>;

  /// What happens to the connection once started.
  struct Events
  {
    std::function<void(bool session_present)> connected;
    std::function<void(const std::string & reason)> disconnected;
    std::function<void(const std::string & topic, const std::string & payload)> message;
  };

  virtual ~MqttClient() = default;

  /// Begin connecting, and reconnecting whenever the connection drops
  /// (non-blocking). \returns false if the client could not start.
  virtual bool start(Events events) = 0;
  virtual void stop() = 0;

  /// Each \returns false if the packet could not be submitted. \p on_done, if
  /// set, is called later with how the publish ended.
  virtual bool publish(
    const std::string & topic, const std::string & payload, Qos qos,
    PublishCallback on_done) = 0;
  virtual bool subscribe(const std::string & filter, Qos qos, SubAckCallback on_suback) = 0;
  virtual bool unsubscribe(const std::string & filter) = 0;
};

}  // namespace transport
}  // namespace aws_iot_bridge

#endif  // AWS_IOT_BRIDGE__TRANSPORT__MQTT_CLIENT_HPP_
