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

#ifndef AWS_IOT_BRIDGE__TRANSPORT__GREENGRASS_IPC_CLIENT_HPP_
#define AWS_IOT_BRIDGE__TRANSPORT__GREENGRASS_IPC_CLIENT_HPP_

#include <memory>
#include <string>

#include "aws_iot_bridge/transport/mqtt_client.hpp"

namespace aws_iot_bridge
{
namespace transport
{

/// MqttClient over Greengrass IPC (the AWS IoT Device SDK's Greengrass IPC
/// client): the Greengrass runtime owns the MQTT connection to AWS IoT Core,
/// and this component publishes and subscribes through it. Used when running
/// as a Greengrass component (Greengrass Lite, or a Nucleus release with
/// SubscribeToIoTCoreConnectionStatus).
///
/// How IPC maps onto MqttClient:
/// - connected/disconnected follow the runtime's IoT Core connection status.
///   The runtime keeps our subscriptions across its reconnects, so a CONNECTED
///   reports session_present = true, except the first one after the IPC
///   connection (re)opened: the IPC streams, and so the subscriptions, are
///   then gone. A lost IPC connection reports disconnected and is reopened
///   with backoff.
/// - A subscription is one SubscribeToIoTCore stream; its response counts as
///   the SUBACK (granted), an error response as no SUBACK. unsubscribe()
///   closes the stream.
/// - publish() is PublishToIoTCore; its error response is the
///   PublishResult's error.
/// While the IPC connection is down, publish() and subscribe() report the
/// failure through their callbacks rather than failing the submit.
///
/// Holds the SDK runtime's ApiHandle, of which a process may have only one at a
/// time: transport::create() makes one MqttClient per process.
class GreengrassIpcClient : public MqttClient
{
public:
  GreengrassIpcClient();
  ~GreengrassIpcClient() override;

  /// Connects to the runtime's IPC socket (named by the environment Greengrass
  /// gives its components) and subscribes to the IoT Core connection status.
  /// \throws TransportError if either fails, e.g. on a runtime without
  /// SubscribeToIoTCoreConnectionStatus.
  bool start(Events events) override;
  void stop() override;
  bool publish(
    const std::string & topic, const std::string & payload, Qos qos,
    PublishCallback on_done) override;
  bool subscribe(const std::string & filter, Qos qos, SubAckCallback on_suback) override;
  bool unsubscribe(const std::string & filter) override;

private:
  class Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace transport
}  // namespace aws_iot_bridge

#endif  // AWS_IOT_BRIDGE__TRANSPORT__GREENGRASS_IPC_CLIENT_HPP_
