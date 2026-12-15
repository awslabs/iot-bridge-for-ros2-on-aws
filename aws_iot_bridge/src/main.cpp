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

// `ros2 run aws_iot_bridge aws_iot_bridge [<node> ...]`: the connection node plus
// the named bridge/utility nodes (all of them if none are named) in ONE process
// and executor, sharing one AWS IoT connection (manual composition).
//
// The same arrangement as loading the components into a container, without
// the container's load_node service calls: a lost load_node reply (a known
// Fast DDS service discovery race) hangs `ros2 launch` with only the
// connection node loaded. The nodes are still components; they can be loaded
// into any container too.

#include <exception>
#include <functional>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "aws_iot_bridge/actions_bridge_node.hpp"
#include "aws_iot_bridge/parameters_bridge_node.hpp"
#include "aws_iot_bridge/services_bridge_node.hpp"
#include "aws_iot_bridge/topics_bridge_node.hpp"
#include "aws_iot_bridge/connection_node.hpp"
#include "aws_iot_bridge/diagnostics_reporter_node.hpp"
#include "aws_iot_bridge/rosbag_uploader_node.hpp"
#include "rclcpp/rclcpp.hpp"

namespace
{

using MakeNode = std::function<rclcpp::Node::SharedPtr()>;

template<typename NodeT>
MakeNode make()
{
  return [] {return std::make_shared<NodeT>();};
}

// In the order they are created when all are run.
const std::vector<std::pair<std::string, MakeNode>> & bridge_nodes()
{
  using namespace aws_iot_bridge;  // NOLINT(build/namespaces)
  static const std::vector<std::pair<std::string, MakeNode>> nodes = {
    {"topics_bridge", make<TopicsBridgeNode>()},
    {"parameters_bridge", make<ParametersBridgeNode>()},
    {"services_bridge", make<ServicesBridgeNode>()},
    {"actions_bridge", make<ActionsBridgeNode>()},
    {"rosbag_uploader", make<RosbagUploaderNode>()},
    {"diagnostics_reporter", make<DiagnosticsReporterNode>()},
  };
  return nodes;
}

/// The nodes named in \p args (all if none), in bridge_nodes() order.
/// \throws std::invalid_argument for a name that is not a node.
std::vector<MakeNode> selected(const std::vector<std::string> & args)
{
  const std::set<std::string> wanted(args.begin(), args.end());
  std::set<std::string> unknown = wanted;
  std::vector<MakeNode> makers;
  for (const auto & [name, maker] : bridge_nodes()) {
    if (wanted.empty() || wanted.count(name) > 0) {
      makers.push_back(maker);
      unknown.erase(name);
    }
  }
  if (!unknown.empty()) {
    std::string names;
    for (const auto & [name, maker] : bridge_nodes()) {
      names += (names.empty() ? "" : ", ") + name;
    }
    throw std::invalid_argument(
            "unknown node '" + *unknown.begin() + "' (nodes: " + names + ")");
  }
  return makers;
}

}  // namespace

int main(int argc, char ** argv)
{
  // argv[0] and anything that is not a ROS argument; the rest are node names.
  const auto args = rclcpp::init_and_remove_ros_arguments(argc, argv);
  int rc = 0;
  try {
    const auto makers = selected({args.begin() + 1, args.end()});
    rclcpp::executors::SingleThreadedExecutor exec;
    // First: the other nodes throw if no connection has been registered yet.
    std::vector<rclcpp::Node::SharedPtr> nodes{std::make_shared<aws_iot_bridge::ConnectionNode>()};
    for (const auto & make_node : makers) {
      nodes.push_back(make_node());
    }
    for (const auto & node : nodes) {
      exec.add_node(node);
    }
    exec.spin();
  } catch (const std::exception & e) {
    RCLCPP_FATAL(rclcpp::get_logger("aws_iot_bridge"), "%s", e.what());
    rc = 1;
  }
  rclcpp::shutdown();
  return rc;
}
