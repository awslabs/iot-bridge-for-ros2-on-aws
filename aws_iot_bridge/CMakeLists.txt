cmake_minimum_required(VERSION 3.16)
project(aws_iot_bridge)

# Optimised, with debug information, unless a build type is given (most who
# build from source just run the bridge). Developers: -DCMAKE_BUILD_TYPE=Debug.
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()

if(NOT CMAKE_CXX_STANDARD)
  set(CMAKE_CXX_STANDARD 17)
  set(CMAKE_CXX_STANDARD_REQUIRED ON)
endif()

# The executable and every test link the shared library below, which carries the
# statically linked SDK. Don't relink them all when only the library changed:
# they load it at run time (a change to a header they include still rebuilds
# them). A one-file change then rebuilds in seconds instead of ~40 s.
if(NOT DEFINED CMAKE_LINK_DEPENDS_NO_SHARED)
  set(CMAKE_LINK_DEPENDS_NO_SHARED ON)
endif()

if(CMAKE_COMPILER_IS_GNUCXX OR CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  add_compile_options(-Wall -Wextra -Wpedantic)
  # Identical code-generation flags for every target, so the one precompiled
  # header built with the library (below) is valid for the executable and
  # the tests too. (The shared library needs -fPIC; compilers refuse a precompiled
  # header built with different -fPIC/-fPIE settings.)
  add_compile_options(-fPIC)

  # Line-coverage build: colcon build --cmake-args -DCMAKE_BUILD_TYPE=Debug -DENABLE_COVERAGE=ON
  option(ENABLE_COVERAGE "Instrument the code for gcov/gcovr coverage reports" OFF)
  if(ENABLE_COVERAGE)
    add_compile_options(--coverage -O0)
    add_link_options(--coverage)
  endif()
endif()

find_package(ament_cmake REQUIRED)
find_package(rclcpp REQUIRED)
find_package(rclcpp_components REQUIRED)
find_package(std_msgs REQUIRED)
find_package(rcl_interfaces REQUIRED)
find_package(rclcpp_action REQUIRED)
find_package(rmw REQUIRED)
find_package(rcpputils REQUIRED)
find_package(rosidl_typesupport_cpp REQUIRED)
find_package(rosidl_typesupport_introspection_cpp REQUIRED)
find_package(rosidl_runtime_cpp REQUIRED)
find_package(rosbag2_interfaces REQUIRED)
find_package(diagnostic_msgs REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(JSONCPP REQUIRED jsoncpp)

# AWS IoT Device SDK for C++ v2 (provides aws-crt-cpp MQTT5 + GreengrassIpc),
# from the aws_iot_device_sdk_cpp_v2_vendor package: finding that package puts
# the SDK's prefix (its opt/ directory) on CMAKE_PREFIX_PATH.
find_package(aws_iot_device_sdk_cpp_v2_vendor REQUIRED)
# The system's shared libcrypto, the one libcurl and the DDS load too. s2n's
# lookup otherwise links libcrypto.a when BUILD_SHARED_LIBS is not defined yet.
set(S2N_USE_CRYPTO_SHARED_LIBS ON)
find_package(aws-crt-cpp REQUIRED)
find_package(GreengrassIpc-cpp REQUIRED)
find_package(CURL REQUIRED)

# ---------------------------------------------------------------------------
# Shared library target: transport + common helpers + the node classes. SHARED
# because the node classes are also rclcpp_components (loaded by
# component_container via class_loader) so they can share one connection.
# src/adapters/ holds the only code that uses the AWS IoT Device SDK (its MQTT5
# and Greengrass IPC clients) and libcurl; unit tests mock what it implements
# (MqttClient, the upload function) and coverage leaves it to the end-to-end
# tests.
# ---------------------------------------------------------------------------
add_library(${PROJECT_NAME} SHARED
  src/adapters/direct_mqtt_client.cpp
  src/adapters/greengrass_ipc_client.cpp
  src/adapters/http_put.cpp
  src/transport/connection_status_publisher.cpp
  src/transport/subscription_registry.cpp
  src/transport/connection_registry.cpp
  src/transport/transport_factory.cpp
  src/transport/mqtt_transport.cpp
  src/common/bag_file.cpp
  src/common/executor_queue.cpp
  src/common/graph_watcher.cpp
  src/common/json_util.cpp
  src/common/notifying_generic_client.cpp
  src/common/one_shot_timer.cpp
  src/common/retrying_request.cpp
  src/common/ros_names.cpp
  src/common/s3_presigned_url.cpp
  src/common/shadow_client.cpp
  src/common/allowlists_file.cpp
  src/common/commands_client.cpp
  src/common/commands_router.cpp
  src/common/jobs_client.cpp
  src/common/action_job_runner.cpp
  src/common/service_command_runner.cpp
  src/common/rosbag_uploader_runner.cpp
  src/common/parameter_shadow_runner.cpp
  src/common/topics_allowlist.cpp
  src/common/diagnostics_reporter_runner.cpp
  src/common/upload_worker.cpp
  src/common/param_json.cpp
  src/common/introspection_json.cpp
  src/common/introspection_json_codec.cpp
  src/connection_node.cpp
  src/topics_bridge_node.cpp
  src/parameters_bridge_node.cpp
  src/services_bridge_node.cpp
  src/actions_bridge_node.cpp
  src/rosbag_uploader_node.cpp
  src/diagnostics_reporter_node.cpp
)
target_include_directories(${PROJECT_NAME} PUBLIC
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
  ${JSONCPP_INCLUDE_DIRS}
)
# aws_iot_bridge/version.hpp: the version in package.xml, for the start-up log line.
ament_package_xml()
configure_file(cmake/version.hpp.in
  "${CMAKE_CURRENT_BINARY_DIR}/generated/aws_iot_bridge/version.hpp" @ONLY)
target_include_directories(${PROJECT_NAME} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_link_libraries(${PROJECT_NAME}
  ${JSONCPP_LIBRARIES} AWS::aws-crt-cpp AWS::GreengrassIpc-cpp CURL::libcurl)
# The SDK is linked in statically: keep its symbols out of this library's
# exports, so another copy of the AWS Common Runtime in the same process (for
# example in a node composed into the same container) binds to its own.
if(UNIX AND NOT APPLE)
  target_link_options(${PROJECT_NAME} PRIVATE "LINKER:--exclude-libs,ALL")
endif()
# No <target>_EXPORTS define (nothing uses it): it would make the library's
# command line differ from the executable's, and the precompiled header
# (below) is only reusable between identical ones.
set_target_properties(${PROJECT_NAME} PROPERTIES DEFINE_SYMBOL "")
# Exported CMake targets, not ament_target_dependencies(): deprecated in Kilted,
# removed in Lyrical. Message packages export ${<pkg>_TARGETS}.
target_link_libraries(${PROJECT_NAME}
  rclcpp::rclcpp
  rclcpp_components::component
  rclcpp_action::rclcpp_action
  ${std_msgs_TARGETS}
  ${rcl_interfaces_TARGETS}
  rmw::rmw
  rcpputils::rcpputils
  rosidl_typesupport_cpp::rosidl_typesupport_cpp
  rosidl_typesupport_introspection_cpp::rosidl_typesupport_introspection_cpp
  rosidl_runtime_cpp::rosidl_runtime_cpp
  ${rosbag2_interfaces_TARGETS}
  ${diagnostic_msgs_TARGETS}
)

# rclcpp.hpp is most of the compile time of every file; precompile it once here
# and reuse it in the executable and tests below.
target_precompile_headers(${PROJECT_NAME} PRIVATE <rclcpp/rclcpp.hpp>)

# Composable nodes (ros2 component types aws_iot_bridge). Load ConnectionNode plus
# any subset of the others into ONE process to share a single AWS IoT
# connection: a component_container, or the executable below.
rclcpp_components_register_nodes(${PROJECT_NAME}
  "aws_iot_bridge::ConnectionNode"
  "aws_iot_bridge::TopicsBridgeNode"
  "aws_iot_bridge::ParametersBridgeNode"
  "aws_iot_bridge::ServicesBridgeNode"
  "aws_iot_bridge::ActionsBridgeNode"
  "aws_iot_bridge::RosbagUploaderNode"
  "aws_iot_bridge::DiagnosticsReporterNode"
)

# ---------------------------------------------------------------------------
# The executable: the connection node plus any of the others in one process
# (manual composition; launch/aws_iot_bridge.launch.py runs it). Installed as
# lib/aws_iot_bridge/aws_iot_bridge (the target needs another name than the
# library's).
# ---------------------------------------------------------------------------
add_executable(${PROJECT_NAME}_exe src/main.cpp)
set_target_properties(${PROJECT_NAME}_exe PROPERTIES OUTPUT_NAME ${PROJECT_NAME})
target_link_libraries(${PROJECT_NAME}_exe ${PROJECT_NAME})
target_precompile_headers(${PROJECT_NAME}_exe REUSE_FROM ${PROJECT_NAME})

# ---------------------------------------------------------------------------
# Install
# ---------------------------------------------------------------------------
install(TARGETS ${PROJECT_NAME}
  ARCHIVE DESTINATION lib
  LIBRARY DESTINATION lib
  RUNTIME DESTINATION bin
)
install(TARGETS ${PROJECT_NAME}_exe
  DESTINATION lib/${PROJECT_NAME}
)
install(DIRECTORY launch
  DESTINATION share/${PROJECT_NAME}
)

# ---------------------------------------------------------------------------
# Testing
# ---------------------------------------------------------------------------
if(BUILD_TESTING)
  find_package(ament_lint_auto REQUIRED)
  ament_lint_auto_find_test_dependencies()

  find_package(ament_cmake_gtest REQUIRED)
  find_package(ament_cmake_gmock REQUIRED)
  # Tests that create ROS nodes run "isolated": each gets a ROS domain no other
  # running test uses, so tests can run in parallel without hearing each other.
  find_package(ament_cmake_ros REQUIRED)

  ament_add_ros_isolated_gtest(test_connection_status_publisher
    test/test_connection_status_publisher.cpp test/ros_environment.cpp)
  target_link_libraries(test_connection_status_publisher ${PROJECT_NAME})

  ament_add_gmock(test_transport_contract test/test_transport_contract.cpp)
  target_include_directories(test_transport_contract PRIVATE test)
  target_link_libraries(test_transport_contract ${PROJECT_NAME})

  ament_add_ros_isolated_gmock(test_mqtt_transport test/test_mqtt_transport.cpp test/ros_environment.cpp)
  target_link_libraries(test_mqtt_transport ${PROJECT_NAME})

  ament_add_gtest(test_subscription_registry test/test_subscription_registry.cpp)
  target_link_libraries(test_subscription_registry ${PROJECT_NAME})

  ament_add_gtest(test_allowlists_file test/test_allowlists_file.cpp)
  target_include_directories(test_allowlists_file PRIVATE test)
  target_link_libraries(test_allowlists_file ${PROJECT_NAME})

  ament_add_ros_isolated_gtest(
    test_parameter_descriptors test/test_parameter_descriptors.cpp test/ros_environment.cpp)
  target_link_libraries(test_parameter_descriptors ${PROJECT_NAME})

  ament_add_ros_isolated_gmock(test_shared_connection test/test_shared_connection.cpp test/ros_environment.cpp)
  target_include_directories(test_shared_connection PRIVATE test)
  target_link_libraries(test_shared_connection ${PROJECT_NAME})

  ament_add_gtest(test_json_util test/test_json_util.cpp)
  target_link_libraries(test_json_util ${PROJECT_NAME})

  ament_add_gtest(test_param_json test/test_param_json.cpp)
  target_link_libraries(test_param_json ${PROJECT_NAME})

  ament_add_ros_isolated_gtest(test_executor_queue test/test_executor_queue.cpp test/ros_environment.cpp)
  target_link_libraries(test_executor_queue ${PROJECT_NAME})

  ament_add_ros_isolated_gtest(test_upload_worker test/test_upload_worker.cpp test/ros_environment.cpp)
  target_link_libraries(test_upload_worker ${PROJECT_NAME})

  ament_add_ros_isolated_gtest(test_graph_watcher test/test_graph_watcher.cpp test/ros_environment.cpp)
  target_link_libraries(test_graph_watcher ${PROJECT_NAME})
  target_link_libraries(test_graph_watcher ${std_msgs_TARGETS})

  ament_add_ros_isolated_gtest(test_one_shot_timer test/test_one_shot_timer.cpp test/ros_environment.cpp)
  target_link_libraries(test_one_shot_timer ${PROJECT_NAME})

  ament_add_gtest(test_bag_file test/test_bag_file.cpp)
  target_link_libraries(test_bag_file ${PROJECT_NAME})

  ament_add_gtest(test_s3_presigned_url test/test_s3_presigned_url.cpp)
  target_link_libraries(test_s3_presigned_url ${PROJECT_NAME})

  ament_add_gtest(test_retrying_request test/test_retrying_request.cpp)
  target_link_libraries(test_retrying_request ${PROJECT_NAME})

  ament_add_gmock(test_shadow_client test/test_shadow_client.cpp)
  target_include_directories(test_shadow_client PRIVATE test)
  target_link_libraries(test_shadow_client ${PROJECT_NAME})

  ament_add_gmock(test_jobs_client test/test_jobs_client.cpp)
  target_include_directories(test_jobs_client PRIVATE test)
  target_link_libraries(test_jobs_client ${PROJECT_NAME})

  ament_add_gtest(test_action_job_runner test/test_action_job_runner.cpp)
  target_link_libraries(test_action_job_runner ${PROJECT_NAME})

  ament_add_gtest(test_service_command_runner test/test_service_command_runner.cpp)
  target_link_libraries(test_service_command_runner ${PROJECT_NAME})

  ament_add_gtest(test_rosbag_uploader_runner test/test_rosbag_uploader_runner.cpp)
  target_link_libraries(test_rosbag_uploader_runner ${PROJECT_NAME})

  ament_add_gtest(test_parameter_shadow_runner test/test_parameter_shadow_runner.cpp)
  target_link_libraries(test_parameter_shadow_runner ${PROJECT_NAME})

  ament_add_gtest(test_topics_allowlist test/test_topics_allowlist.cpp)
  target_link_libraries(test_topics_allowlist ${PROJECT_NAME})

  ament_add_gtest(test_diagnostics_reporter_runner test/test_diagnostics_reporter_runner.cpp)
  target_link_libraries(test_diagnostics_reporter_runner ${PROJECT_NAME})
  target_link_libraries(test_diagnostics_reporter_runner ${diagnostic_msgs_TARGETS})

  ament_add_ros_isolated_gmock(test_actions_bridge test/test_actions_bridge.cpp test/ros_environment.cpp)
  target_include_directories(test_actions_bridge PRIVATE test)
  target_link_libraries(test_actions_bridge ${PROJECT_NAME})
  find_package(example_interfaces REQUIRED)
  target_link_libraries(test_actions_bridge ${example_interfaces_TARGETS} rclcpp_action::rclcpp_action)

  ament_add_ros_isolated_gmock(test_rosbag_uploader test/test_rosbag_uploader.cpp test/ros_environment.cpp)
  target_include_directories(test_rosbag_uploader PRIVATE test)
  target_link_libraries(test_rosbag_uploader ${PROJECT_NAME})
  target_link_libraries(test_rosbag_uploader ${rosbag2_interfaces_TARGETS})

  ament_add_ros_isolated_gmock(test_diagnostics_reporter test/test_diagnostics_reporter.cpp test/ros_environment.cpp)
  target_include_directories(test_diagnostics_reporter PRIVATE test)
  target_link_libraries(test_diagnostics_reporter ${PROJECT_NAME})
  target_link_libraries(test_diagnostics_reporter ${diagnostic_msgs_TARGETS})

  ament_add_ros_isolated_gmock(test_parameters_bridge test/test_parameters_bridge.cpp test/ros_environment.cpp)
  target_include_directories(test_parameters_bridge PRIVATE test)
  target_link_libraries(test_parameters_bridge ${PROJECT_NAME})
  target_link_libraries(test_parameters_bridge ${rcl_interfaces_TARGETS})

  find_package(std_srvs REQUIRED)
  ament_add_ros_isolated_gmock(test_services_bridge test/test_services_bridge.cpp test/ros_environment.cpp)
  target_include_directories(test_services_bridge PRIVATE test)
  target_link_libraries(test_services_bridge ${PROJECT_NAME})
  target_link_libraries(test_services_bridge ${std_srvs_TARGETS})

  ament_add_ros_isolated_gtest(test_notifying_generic_client test/test_notifying_generic_client.cpp test/ros_environment.cpp)
  target_link_libraries(test_notifying_generic_client ${PROJECT_NAME})
  target_link_libraries(test_notifying_generic_client ${std_srvs_TARGETS})

  ament_add_gtest(test_rate_limiter test/test_rate_limiter.cpp)
  target_link_libraries(test_rate_limiter ${PROJECT_NAME})
  ament_add_gtest(test_ros_names test/test_ros_names.cpp)
  target_link_libraries(test_ros_names ${PROJECT_NAME})

  ament_add_ros_isolated_gmock(test_topics_bridge test/test_topics_bridge.cpp test/ros_environment.cpp)
  target_include_directories(test_topics_bridge PRIVATE test)
  target_link_libraries(test_topics_bridge ${PROJECT_NAME})
  target_link_libraries(test_topics_bridge ${std_msgs_TARGETS})

  find_package(geometry_msgs REQUIRED)
  find_package(sensor_msgs REQUIRED)
  ament_add_gtest(test_introspection_json_codec test/test_introspection_json_codec.cpp)
  target_link_libraries(test_introspection_json_codec ${PROJECT_NAME})
  target_link_libraries(test_introspection_json_codec
    ${std_msgs_TARGETS} ${geometry_msgs_TARGETS} ${sensor_msgs_TARGETS})

  ament_add_gtest(test_introspection_json test/test_introspection_json.cpp)
  target_link_libraries(test_introspection_json ${PROJECT_NAME})
  target_link_libraries(test_introspection_json
    ${std_msgs_TARGETS} ${geometry_msgs_TARGETS} ${sensor_msgs_TARGETS} ${rcl_interfaces_TARGETS}
    ${example_interfaces_TARGETS})

  get_directory_property(_all_targets BUILDSYSTEM_TARGETS)
  foreach(_target ${_all_targets})
    if(_target MATCHES "^test_")
      target_precompile_headers(${_target} REUSE_FROM ${PROJECT_NAME})
    endif()
  endforeach()
endif()

ament_package()
