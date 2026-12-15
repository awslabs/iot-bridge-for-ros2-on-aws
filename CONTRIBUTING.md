# Contributing Guidelines

Thank you for your interest in contributing to IoT Bridge for ROS 2 on AWS. Whether it's a bug
report, a new feature, a correction or additional documentation, we welcome your contribution.
Please read this document before you submit an issue or a pull request, so that we have the
information we need to respond to it.

## Reporting bugs and requesting features

Use the GitHub issue tracker. Before you file an issue, check the existing open and recently closed
issues for a duplicate. When you report a bug, please include as much of the following as you can:

* A reproducible test case or a series of steps.
* The version of the code you are using (the commit, for a build from source).
* The ROS 2 distribution, the architecture, and how the bridge connects (standalone, or as an AWS
  IoT Greengrass component).
* Any changes you have made to the code, the allowlists file or the IoT policy that are relevant.
* Relevant lines of the bridge's log. Remove certificate and key paths, account IDs and presigned
  URLs first.

## Contributing code

Contributions through pull requests are welcome. Before you send one, please check that:

1. You are working against the latest source on the `main` branch.
2. You have checked the existing open and recently merged pull requests, so that you don't
   duplicate someone's work.
3. You have opened an issue to discuss any significant work, so that we can agree on it before you
   invest your time.

To send a pull request:

1. Fork the repository.
2. Modify the source, and focus on the change you are making. Reformatting unrelated code makes it
   hard to review.
3. Build the package and make sure `colcon test` passes, including the linters. See
   [Development and testing](docs/development.md) and [Building](docs/build.md). Add or update unit
   tests for the behaviour you change. A change that affects the AWS IoT side may also need an
   [end-to-end test](docs/e2e-tests.md); say in the pull request if you couldn't run those, and
   a maintainer will.
4. Update the documentation under `docs/` and the README when you change a behaviour, a name, or a
   configuration key.
5. Commit with a clear message, and send the pull request. Respond to any review comments.

GitHub's documentation on [forking a repository](https://help.github.com/articles/fork-a-repo/)
and [creating a pull request](https://help.github.com/articles/creating-a-pull-request/) has more
detail.

### Source files

Every source file (`.cpp`, `.hpp`, `.py`, `.sh`, `.cmake`) starts with the license header used in
the existing files. Comments describe what the code does now; keep history and ticket numbers out
of them.

## Code of Conduct

This project has adopted the [Amazon Open Source Code of Conduct](https://aws.github.io/code-of-conduct).
For more information see the [Code of Conduct FAQ](https://aws.github.io/code-of-conduct-faq) or
contact opensource-codeofconduct@amazon.com with any additional questions or comments.

## Security issue notifications

If you discover a potential security issue in this project we ask that you notify AWS/Amazon
Security via our [vulnerability reporting page](https://aws.amazon.com/security/vulnerability-reporting/).
Please do **not** create a public GitHub issue.

## Licensing

See the [LICENSE](LICENSE) file for our project's licensing. We will ask you to confirm the
licensing of your contribution.
