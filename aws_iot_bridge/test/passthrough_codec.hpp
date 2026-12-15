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

#ifndef PASSTHROUGH_CODEC_HPP_
#define PASSTHROUGH_CODEC_HPP_

#include <cstring>
#include <string>

#include "aws_iot_bridge/common/message_codec.hpp"

namespace aws_iot_bridge
{
namespace common
{

/// Identity codec: the cloud payload is the raw serialized (CDR) bytes.
///
/// Used by tests of the topics bridge control plane: the round-trip is
/// lossless, so they can assert exact payload propagation without caring
/// about message types.
class PassthroughCodec : public MessageCodec
{
public:
  std::string encode(
    const std::string & /*type_name*/,
    const rclcpp::SerializedMessage & msg) override
  {
    const auto & rcl = msg.get_rcl_serialized_message();
    return std::string(reinterpret_cast<const char *>(rcl.buffer), rcl.buffer_length);
  }

  rclcpp::SerializedMessage decode(
    const std::string & /*type_name*/,
    const std::string & payload) override
  {
    rclcpp::SerializedMessage msg(payload.size());
    auto & rcl = msg.get_rcl_serialized_message();
    std::memcpy(rcl.buffer, payload.data(), payload.size());
    rcl.buffer_length = payload.size();
    return msg;
  }
};

}  // namespace common
}  // namespace aws_iot_bridge

#endif  // PASSTHROUGH_CODEC_HPP_
