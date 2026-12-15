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

#ifndef AWS_IOT_BRIDGE__COMMON__S3_PRESIGNED_URL_HPP_
#define AWS_IOT_BRIDGE__COMMON__S3_PRESIGNED_URL_HPP_

#include <string>

namespace aws_iot_bridge
{
namespace common
{

/// Checks that \p url is a presigned Amazon S3 URL, the only place the bridge
/// uploads to on behalf of a Command: an `https` URL whose host is an S3
/// endpoint (virtual-hosted `<bucket>.s3.<region>.amazonaws.com`, path-style
/// `s3.<region>.amazonaws.com`, the legacy `s3.amazonaws.com` and
/// `s3-<region>`, dual-stack, FIPS, access point and transfer-acceleration
/// forms, in the `amazonaws.com` and `amazonaws.com.cn` domains) and whose
/// query carries a signature (Signature Version 4 `X-Amz-Signature`, or
/// Version 2 `Signature` with `AWSAccessKeyId` and `Expires`). No user
/// information, no port other than 443, and nothing but printable ASCII.
/// S3-compatible stores and custom domains are not accepted.
///
/// \returns "" if it is, else why not.
std::string check_s3_presigned_url(const std::string & url);

}  // namespace common
}  // namespace aws_iot_bridge

#endif  // AWS_IOT_BRIDGE__COMMON__S3_PRESIGNED_URL_HPP_
