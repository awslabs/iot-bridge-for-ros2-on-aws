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

#ifndef AWS_IOT_BRIDGE__COMMON__INTROSPECTION_JSON_CODEC_HPP_
#define AWS_IOT_BRIDGE__COMMON__INTROSPECTION_JSON_CODEC_HPP_

#include <map>
#include <memory>
#include <mutex>
#include <string>

#include "aws_iot_bridge/common/message_codec.hpp"
#include "rcpputils/shared_library.hpp"
#include "rosidl_runtime_cpp/message_type_support_decl.hpp"

namespace aws_iot_bridge
{
namespace common
{

/// Converts ROS messages to/from JSON using runtime type introspection.
///
/// The topics bridge's cloud wire format: a JSON object whose structure
/// mirrors the `.msg` definition: field names become JSON keys, nested
/// messages become nested objects, and arrays/sequences become JSON arrays.
///
/// It works for ANY message type with no compile-time dependency on the type:
/// for a given type name (e.g. "nav_msgs/msg/Odometry") it dynamically loads
/// two typesupports from that type's shared library —
///   - rosidl_typesupport_cpp           (used by rmw_serialize/rmw_deserialize)
///   - rosidl_typesupport_introspection_cpp (field-by-field layout for JSON)
/// — then:
///   encode: rmw_deserialize CDR bytes into a temporary typed message buffer,
///           walk the introspection fields to emit JSON.
///   decode: parse JSON into a temporary typed message buffer (walking fields),
///           rmw_serialize it back to CDR bytes.
///
/// Loaded libraries and resolved handles are cached per type name, so the
/// dynamic-load cost is paid once per type.
///
/// \note 64-bit integers are written and read exactly; a consumer that parses
///   JSON numbers as doubles (e.g. JavaScript) loses precision above 2^53.
class IntrospectionJsonCodec : public MessageCodec
{
public:
  IntrospectionJsonCodec() = default;
  ~IntrospectionJsonCodec() override = default;

  std::string encode(
    const std::string & type_name,
    const rclcpp::SerializedMessage & msg) override;

  rclcpp::SerializedMessage decode(
    const std::string & type_name,
    const std::string & payload) override;

private:
  /// Everything needed to work with one message type, resolved once and cached.
  struct TypeSupport
  {
    // The shared libraries MUST outlive the handles that point into them.
    std::shared_ptr<rcpputils::SharedLibrary> rmw_library;
    std::shared_ptr<rcpputils::SharedLibrary> introspection_library;
    const rosidl_message_type_support_t * rmw_handle = nullptr;
    const rosidl_message_type_support_t * introspection_handle = nullptr;
  };

  /// Resolve (and cache) the typesupports for \p type_name. Throws
  /// std::runtime_error if the type's libraries can't be found/loaded.
  /// Thread-safe: encode (executor) and decode (transport thread) run
  /// concurrently; std::map references stay valid across inserts.
  const TypeSupport & get_type_support(const std::string & type_name);

  std::mutex cache_mutex_;
  std::map<std::string, TypeSupport> cache_;
};

}  // namespace common
}  // namespace aws_iot_bridge

#endif  // AWS_IOT_BRIDGE__COMMON__INTROSPECTION_JSON_CODEC_HPP_
