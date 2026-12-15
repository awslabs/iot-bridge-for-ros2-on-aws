# Development and testing

## Unit tests and linters

`colcon test` runs the package's unit tests (GoogleTest and GoogleMock: the nodes in-process with
real ROS peers, only the cloud connection mocked) and the standard ROS linters
(`ament_lint_common`). No AWS account is needed. See [Building](build.md#building-from-source)
for the build.

```
colcon test --packages-select aws_iot_bridge
colcon test-result --all
```

`colcon test-result --all` lists each test executable and linter with its counts; without `--all`
only the summary line is printed. Add `--verbose` to see each failure's message (it adds nothing when
nothing fails). `colcon test` itself exits 0 even when tests fail, unless given
`--return-code-on-test-failure`. The skipped tests are cppcheck's: `ament_cppcheck` skips every file
with cppcheck 2.13 (Ubuntu 24.04's), for its performance issues.

## Unit test coverage

CI reports unit test line coverage of `aws_iot_bridge/src` in every job (branch counts depend on the
compiler, so compare them within one distribution and architecture), except `src/adapters`: the only
code using the AWS IoT Device SDK and libcurl, which the unit tests replace with mocks and the
end-to-end tests cover. To measure it locally, build with coverage in a separate build directory (so
the normal build is untouched), run the tests, then report with [gcovr](https://gcovr.com)
(`sudo apt install gcovr`):

```
colcon build --packages-select aws_iot_bridge --build-base build_coverage \
  --install-base install_coverage --cmake-args -DCMAKE_BUILD_TYPE=Debug -DENABLE_COVERAGE=ON
find build_coverage -name '*.gcda' -delete    # counters from earlier runs
(cd build_coverage/aws_iot_bridge && LD_LIBRARY_PATH=$PWD ctest)
mkdir -p coverage
gcovr --root . --filter 'aws_iot_bridge/src/' --exclude 'aws_iot_bridge/src/main\.cpp$' \
  --exclude 'aws_iot_bridge/src/adapters/' --txt --html-details coverage/index.html \
  --print-summary build_coverage/aws_iot_bridge
```

The table lists the uncovered line numbers of each file, and `coverage/index.html` shows them in the
source.

## End-to-end tests

`e2e_tests/` runs the real bridge against real AWS IoT, with stock ROS peers, standalone and under
Greengrass nucleus lite (pytest, boto3 and an MQTT observer). They need an AWS account and a
dedicated test thing that `e2e_tests/provision.py` creates, and are not run by `colcon test` or CI.
See [End-to-end tests](e2e-tests.md).

## CI

`.github/workflows/ci.yml` (and `.gitlab-ci.yml`) build the packages, run `colcon test` and measure
coverage for every supported distribution on arm64 and amd64 (see
[Supported ROS 2 distributions](../README.md#supported-ros-2-distributions)).
