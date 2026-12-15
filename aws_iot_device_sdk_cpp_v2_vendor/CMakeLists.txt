cmake_minimum_required(VERSION 3.16)
project(aws_iot_device_sdk_cpp_v2_vendor)

# -----------------------------------------------------------------------------
# Vendor package for the AWS IoT Device SDK for C++ v2 (not in rosdep or apt).
#
# It follows ament_vendor()'s layout (ament_cmake_vendor_package): the SDK is
# built in the build tree, staged there, and installed under opt/<package>, so
# it stays out of the install prefix's shared lib/ and include/; a package that
# calls find_package(aws_iot_device_sdk_cpp_v2_vendor) gets that location
# prepended to CMAKE_PREFIX_PATH (CONFIG_EXTRAS) and then finds the SDK with
# find_package(aws-crt-cpp). ament_vendor() itself is not used: it fetches with
# `vcs import --shallow --recursive`, which clones the submodules with full
# history (2.3 GB, measured 2026-11-05) instead of this package's shallow fetch.
#
# The SDK is built against the system's libcrypto (USE_OPENSSL), as its README
# advises when the process also loads the system OpenSSL: the bridge does,
# through libcurl, and so does Fast DDS. So aws-lc, the libcrypto the SDK
# bundles (half of its sources), is not fetched.
# -----------------------------------------------------------------------------

find_package(ament_cmake REQUIRED)
include(ExternalProject)

# Pinned SDK version, by commit: a tag can be moved, a commit cannot. Bump
# deliberately, to a version the bridge has been tested with. This is the
# commit of release v1.45.4, the first release with the Greengrass IPC
# operation SubscribeToIoTCoreConnectionStatus, which the Greengrass transport
# needs.
set(AWS_IOT_SDK_REPOSITORY "https://github.com/aws/aws-iot-device-sdk-cpp-v2.git")
set(AWS_IOT_SDK_VERSION "446a14a01f750ea4dc88773e76372cad4eda41bd")

set(_vendor_prefix "opt/${PROJECT_NAME}")
set(_staging "${CMAKE_CURRENT_BINARY_DIR}/sdk-install")

set(_sdk_cmake_args
  # Where the SDK ends up (its CMake configs are relocatable); it is staged in
  # the build tree and installed there by install() below, as ament_vendor does.
  "-DCMAKE_INSTALL_PREFIX=${CMAKE_INSTALL_PREFIX}/${_vendor_prefix}"
  "-DCMAKE_STAGING_PREFIX=${_staging}"
  -DCMAKE_BUILD_TYPE=RelWithDebInfo
  # Linked into the bridge's shared library; the SDK's own libraries (e.g.
  # GreengrassIpc-cpp) are not position-independent otherwise.
  -DCMAKE_POSITION_INDEPENDENT_CODE=ON
  -DUSE_OPENSSL=ON
  -DBUILD_TESTING=OFF
  -DBUILD_DEPS=ON
)
# A cross build (e.g. for arm64) builds the SDK with the same toolchain.
if(DEFINED CMAKE_TOOLCHAIN_FILE)
  list(APPEND _sdk_cmake_args "-DCMAKE_TOOLCHAIN_FILE=${CMAKE_TOOLCHAIN_FILE}")
endif()

ExternalProject_Add(aws_iot_device_sdk_cpp_v2
  GIT_REPOSITORY   ${AWS_IOT_SDK_REPOSITORY}
  GIT_TAG          ${AWS_IOT_SDK_VERSION}
  # A shallow clone cannot check out a commit by hash; the top repo's whole
  # history is about 10 MB.
  GIT_SHALLOW      FALSE
  # ExternalProject has no "shallow submodules" option (a recursive submodule
  # fetch pulls their full history). So
  # its own submodule step is disabled, and the patch step fetches, at depth 1,
  # the SDK's submodules (aws-crt-cpp, aws-c-iot) and then aws-crt-cpp's own,
  # except aws-lc.
  GIT_SUBMODULES   ""
  PATCH_COMMAND    git -C <SOURCE_DIR> submodule update --init --depth 1
  COMMAND          git -C <SOURCE_DIR>/crt/aws-crt-cpp submodule update --init --recursive
                     --depth 1 -- . ":!crt/aws-lc"
  CMAKE_ARGS       ${_sdk_cmake_args}
  INSTALL_DIR      ${_staging}
  BUILD_ALWAYS     FALSE
  # Large third-party build; keep logs out of the console but on disk.
  LOG_DOWNLOAD     TRUE
  LOG_PATCH        TRUE
  LOG_CONFIGURE    TRUE
  LOG_BUILD        TRUE
  LOG_INSTALL      TRUE
)

install(
  DIRECTORY "${_staging}/"
  DESTINATION "${_vendor_prefix}"
  USE_SOURCE_PERMISSIONS
)

ament_package(CONFIG_EXTRAS "cmake/${PROJECT_NAME}-extras.cmake.in")
