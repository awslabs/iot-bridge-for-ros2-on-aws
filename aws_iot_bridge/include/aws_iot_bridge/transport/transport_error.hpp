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

#ifndef AWS_IOT_BRIDGE__TRANSPORT__TRANSPORT_ERROR_HPP_
#define AWS_IOT_BRIDGE__TRANSPORT__TRANSPORT_ERROR_HPP_

#include <stdexcept>
#include <string>

namespace aws_iot_bridge
{
namespace transport
{

/// Thrown for LOCAL transport failures only (not end-to-end delivery).
///
/// Examples: the AWS IoT Device SDK could not be initialized, or a Greengrass
/// IPC call failed synchronously. It is never thrown to indicate that a
/// published message did or did not reach IoT Core — that is unobservable on
/// the Greengrass path and therefore not part of the contract.
class TransportError : public std::runtime_error
{
public:
  explicit TransportError(const std::string & what_arg)
  : std::runtime_error(what_arg) {}
};

}  // namespace transport
}  // namespace aws_iot_bridge

#endif  // AWS_IOT_BRIDGE__TRANSPORT__TRANSPORT_ERROR_HPP_
