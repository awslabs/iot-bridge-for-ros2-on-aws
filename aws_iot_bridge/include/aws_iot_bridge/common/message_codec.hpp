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

#ifndef AWS_IOT_BRIDGE__COMMON__MESSAGE_CODEC_HPP_
#define AWS_IOT_BRIDGE__COMMON__MESSAGE_CODEC_HPP_

#include <memory>
#include <string>

#include "rclcpp/serialized_message.hpp"

namespace aws_iot_bridge
{
namespace common
{

/// Converts between a ROS serialized message and the cloud wire payload.
///
/// The topics bridge's control plane (allowlist, direction, QoS, throttle) is
/// type-agnostic and leaves all conversion to its MessageCodec, so the
/// conversion strategy is swappable and independently testable.
///
/// Implementations:
///   - IntrospectionJsonCodec: ROS message <-> JSON via
///     rosidl_typesupport_introspection, the cloud format the bridge uses.
///
/// \p type_name is the ROS type (e.g. "nav_msgs/msg/Odometry"), needed by a
/// type-aware codec to locate the message's typesupport.
class MessageCodec
{
public:
  using SharedPtr = std::shared_ptr<MessageCodec>;

  virtual ~MessageCodec() = default;

  /// ROS serialized message -> cloud payload (ROS to IoT Core).
  virtual std::string encode(
    const std::string & type_name,
    const rclcpp::SerializedMessage & msg) = 0;

  /// Cloud payload -> ROS serialized message (IoT Core to ROS).
  virtual rclcpp::SerializedMessage decode(
    const std::string & type_name,
    const std::string & payload) = 0;
};

}  // namespace common
}  // namespace aws_iot_bridge

#endif  // AWS_IOT_BRIDGE__COMMON__MESSAGE_CODEC_HPP_
