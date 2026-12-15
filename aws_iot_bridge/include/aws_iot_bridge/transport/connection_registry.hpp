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

#ifndef AWS_IOT_BRIDGE__TRANSPORT__CONNECTION_REGISTRY_HPP_
#define AWS_IOT_BRIDGE__TRANSPORT__CONNECTION_REGISTRY_HPP_

#include <string>

#include "aws_iot_bridge/transport/transport.hpp"

namespace aws_iot_bridge
{
namespace transport
{

/// The process's shared connection: the transport plus the thing it speaks for.
struct Connection
{
  Transport::SharedPtr transport;
  std::string thing_name;

  explicit operator bool() const {return static_cast<bool>(transport);}
};

/// Where the process's one connection is published for the other nodes.
///
/// Components are constructed with NodeOptions only (by the executable, or a
/// component container), so there is no way to hand them the transport; the
/// connection node sets it here and the bridge/utility nodes read it. Holds only a
/// weak reference, so the registry never keeps the connection alive.
class ConnectionRegistry
{
public:
  /// Called by the connection node once the transport exists.
  static void set(const Transport::SharedPtr & transport, const std::string & thing_name);

  /// Called by the connection node on shutdown.
  static void clear();

  /// The connection, or an empty Connection if none is live.
  static Connection get();

  /// The connection; \throws std::runtime_error with a pointer to the fix if
  /// the connection node has not been loaded yet (load it first).
  static Connection require();
};

}  // namespace transport
}  // namespace aws_iot_bridge

#endif  // AWS_IOT_BRIDGE__TRANSPORT__CONNECTION_REGISTRY_HPP_
