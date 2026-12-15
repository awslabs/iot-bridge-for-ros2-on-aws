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

#include "aws_iot_bridge/transport/connection_registry.hpp"

#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>

namespace aws_iot_bridge
{
namespace transport
{

namespace
{
struct State
{
  std::mutex mutex;
  std::weak_ptr<Transport> transport;
  std::string thing_name;
};

State & get_state()
{
  static State s;
  return s;
}
}  // namespace

void ConnectionRegistry::set(const Transport::SharedPtr & transport, const std::string & thing_name)
{
  State & s = get_state();
  std::lock_guard<std::mutex> lock(s.mutex);
  s.transport = transport;
  s.thing_name = thing_name;
}

void ConnectionRegistry::clear()
{
  State & s = get_state();
  std::lock_guard<std::mutex> lock(s.mutex);
  s.transport.reset();
  s.thing_name.clear();
}

Connection ConnectionRegistry::get()
{
  State & s = get_state();
  std::lock_guard<std::mutex> lock(s.mutex);
  Connection c;
  c.transport = s.transport.lock();
  if (c.transport) {
    c.thing_name = s.thing_name;
  }
  return c;
}

Connection ConnectionRegistry::require()
{
  Connection c = get();
  if (!c) {
    throw std::runtime_error(
            "no AWS IoT connection: load the connection node "
            "(aws_iot_bridge::ConnectionNode) before this node, in the same process");
  }
  return c;
}

}  // namespace transport
}  // namespace aws_iot_bridge
