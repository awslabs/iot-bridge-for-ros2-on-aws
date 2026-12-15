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

#include <gtest/gtest.h>
#include <unistd.h>
#include <utime.h>

#include <atomic>
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "aws_iot_bridge/common/allowlists_file.hpp"
#include "aws_iot_bridge/common/bag_file.hpp"

using aws_iot_bridge::common::read_bag_directories;
using aws_iot_bridge::common::resolve_bag_file;
namespace fs = std::filesystem;

class BagFileTest : public ::testing::Test
{
protected:
  void SetUp() override
  {
    dir_ = fs::temp_directory_path() / ("bag_file_test_" + std::to_string(::getpid()));
    fs::create_directories(dir_);
  }
  void TearDown() override {fs::remove_all(dir_);}

  std::string write(const std::string & name, const std::string & content)
  {
    const fs::path path = dir_ / name;
    std::ofstream(path, std::ios::binary) << content;
    return path.string();
  }

  // What a private key file starts with: the header line only, no key. Written once, so that
  // a secrets scanner does not take the file for a key.
  const std::string key_header_ = "-----BEGIN PRIVATE KEY-----\n";

  // Runs the check against \p directories (default: the test directory); the
  // reason is "" for an allowed bag file.
  std::string check(const std::string & path, std::vector<std::string> directories = {})
  {
    if (directories.empty()) {
      directories.push_back(dir_.string());
    }
    return resolve_bag_file(path, directories, resolved_, size_, not_a_bag_);
  }

  fs::path dir_;
  std::string resolved_;
  std::int64_t size_ = -1;
  bool not_a_bag_ = false;
  const std::string mcap_ = std::string("\x89MCAP0\r\n", 8) + "the rest of the file";
  const std::string sqlite_ = std::string("SQLite format 3\0", 16) + "pages";
  const std::string zstd_ = std::string("\x28\xb5\x2f\xfd", 4) + "frame";
};

TEST_F(BagFileTest, ABagFileIsAcceptedWithItsRealPathAndSize)
{
  const std::string path = write("bag_0.mcap", mcap_);
  EXPECT_EQ(check(path), "");
  EXPECT_FALSE(not_a_bag_);
  EXPECT_EQ(resolved_, fs::canonical(path).string());
  EXPECT_EQ(size_, static_cast<std::int64_t>(mcap_.size()));
}

TEST_F(BagFileTest, EachStorageFormatIsAcceptedWithItsOwnSignature)
{
  EXPECT_EQ(check(write("a.db3", sqlite_)), "");
  EXPECT_EQ(check(write("a.mcap.zstd", zstd_)), "");
  EXPECT_EQ(check(write("a.db3.zstd", zstd_)), "");
}

TEST_F(BagFileTest, ASnapshotsClosedFileNeedsNoMetadataFile)
{
  // The recorder writes metadata.yaml only when it closes.
  EXPECT_FALSE(fs::exists(dir_ / "metadata.yaml"));
  EXPECT_EQ(check(write("out_0.mcap", mcap_)), "");
}

TEST_F(BagFileTest, FilesThatAreNotBagsAreRefusedAsTheSendersFault)
{
  const std::string key = write("private.pem.key", key_header_);
  EXPECT_NE(check(key), "");
  EXPECT_TRUE(not_a_bag_);
  EXPECT_NE(check(write("config.yaml", "a: 1\n")), "");
  EXPECT_TRUE(not_a_bag_);
  EXPECT_NE(check(write("noext", mcap_)), "");
  EXPECT_TRUE(not_a_bag_);
  EXPECT_NE(check(write("a.mcap.txt", mcap_)), "");
  EXPECT_NE(check(write("a.MCAP", mcap_)), "") << "extensions are exact";
}

TEST_F(BagFileTest, ABagNameIsNotEnoughTheFileMustStartLikeOne)
{
  EXPECT_NE(check(write("fake.mcap", key_header_)), "");
  EXPECT_TRUE(not_a_bag_);
  EXPECT_NE(check(write("empty.mcap", "")), "");
  EXPECT_TRUE(not_a_bag_);
  EXPECT_NE(check(write("short.mcap", "\x89MC")), "");
  EXPECT_NE(check(write("wrong.db3", mcap_)), "") << "another format's signature";
  EXPECT_NE(check(write("wrong.mcap", sqlite_)), "");
  EXPECT_NE(check(write("plain.mcap.zstd", mcap_)), "") << "a compressed name needs zstd";
}

TEST_F(BagFileTest, DirectoriesAreRefused)
{
  fs::create_directories(dir_ / "bag.mcap");
  EXPECT_NE(check((dir_ / "bag.mcap").string()), "");
  EXPECT_TRUE(not_a_bag_);
  EXPECT_NE(check(dir_.string()), "");
  EXPECT_TRUE(not_a_bag_);
}

TEST_F(BagFileTest, ASymbolicLinkIsJudgedByWhatItPointsTo)
{
  const std::string secret = write("secret.key", key_header_);
  fs::create_symlink(secret, dir_ / "looks_like_a_bag.mcap");
  EXPECT_NE(check((dir_ / "looks_like_a_bag.mcap").string()), "");
  EXPECT_TRUE(not_a_bag_);

  const std::string bag = write("real.mcap", mcap_);
  fs::create_symlink(bag, dir_ / "link.mcap");
  EXPECT_EQ(check((dir_ / "link.mcap").string()), "");
  EXPECT_EQ(resolved_, fs::canonical(bag).string()) << "what is uploaded is the real file";
}

TEST_F(BagFileTest, DotDotIsFollowedBeforeJudging)
{
  fs::create_directories(dir_ / "sub");
  write("secret.key", key_header_);
  EXPECT_NE(check((dir_ / "sub" / ".." / "secret.key").string()), "");
  EXPECT_TRUE(not_a_bag_);
  write("bag.mcap", mcap_);
  EXPECT_EQ(check((dir_ / "sub" / ".." / "bag.mcap").string()), "");
  EXPECT_EQ(resolved_, fs::canonical(dir_ / "bag.mcap").string());
}

TEST_F(BagFileTest, AFileThatIsNotThereIsAnIoErrorNotTheSendersFault)
{
  const std::string reason = check((dir_ / "missing.mcap").string());
  EXPECT_NE(reason.find("cannot open"), std::string::npos) << reason;
  EXPECT_FALSE(not_a_bag_);
}

TEST_F(BagFileTest, AFileThatCannotBeReadIsAnIoErrorNotTheSendersFault)
{
  if (::geteuid() == 0) {
    GTEST_SKIP() << "root can read any file";
  }
  const std::string path = write("locked.mcap", mcap_);
  fs::permissions(path, fs::perms::none);
  const std::string reason = check(path);
  EXPECT_NE(reason.find("cannot open"), std::string::npos) << reason;
  EXPECT_FALSE(not_a_bag_);
  fs::permissions(path, fs::perms::owner_all);
}

// ---- bag directories ----
TEST_F(BagFileTest, ABagInASubdirectoryIsInItsAncestorsDirectory)
{
  fs::create_directories(dir_ / "bag" / "deeper");
  EXPECT_EQ(check(write("bag/deeper/bag_0.mcap", mcap_)), "");
  EXPECT_EQ(resolved_, fs::canonical(dir_ / "bag" / "deeper" / "bag_0.mcap").string());
}

TEST_F(BagFileTest, ABagOutsideTheDirectoriesIsRefusedAsTheSendersFault)
{
  fs::create_directories(dir_ / "allowed");
  fs::create_directories(dir_ / "other");
  const std::string bag = write("other/bag_0.mcap", mcap_);
  const std::string allowed = (dir_ / "allowed").string();
  EXPECT_NE(check(bag, {allowed}), "");
  EXPECT_TRUE(not_a_bag_);
  EXPECT_EQ(check(bag, {allowed, (dir_ / "other").string()}), "") << "any one directory will do";
}

// /data/bags2 is not inside /data/bags: directories are compared by component.
TEST_F(BagFileTest, ADirectoryWhoseNameStartsLikeAnAllowedOneIsNotInsideIt)
{
  fs::create_directories(dir_ / "bags");
  fs::create_directories(dir_ / "bags2");
  EXPECT_NE(check(write("bags2/bag_0.mcap", mcap_), {(dir_ / "bags").string()}), "");
  EXPECT_TRUE(not_a_bag_);
}

TEST_F(BagFileTest, TheDirectoryItselfIsNotAFileInIt)
{
  EXPECT_NE(check(dir_.string()), "");
  EXPECT_TRUE(not_a_bag_);
}

TEST_F(BagFileTest, ALinkInTheDirectoryToABagOutsideItIsRefused)
{
  fs::create_directories(dir_ / "allowed");
  fs::create_directories(dir_ / "other");
  const std::string bag = write("other/bag_0.mcap", mcap_);
  fs::create_symlink(bag, dir_ / "allowed" / "link.mcap");
  EXPECT_NE(check((dir_ / "allowed" / "link.mcap").string(), {(dir_ / "allowed").string()}), "");
  EXPECT_TRUE(not_a_bag_);
}

TEST_F(BagFileTest, ADotDotThatLeavesTheDirectoryIsRefused)
{
  fs::create_directories(dir_ / "allowed");
  write("bag_0.mcap", mcap_);
  EXPECT_NE(
    check((dir_ / "allowed" / ".." / "bag_0.mcap").string(), {(dir_ / "allowed").string()}), "");
  EXPECT_TRUE(not_a_bag_);
}

TEST_F(BagFileTest, ADirectoryThatIsALinkCountsByWhereItPoints)
{
  fs::create_directories(dir_ / "real");
  fs::create_directory_symlink(dir_ / "real", dir_ / "alias");
  const std::string bag = write("real/bag_0.mcap", mcap_);
  EXPECT_EQ(check(bag, {(dir_ / "alias").string()}), "");
}

TEST_F(BagFileTest, ADirectoryThatDoesNotExistMatchesNothing)
{
  EXPECT_NE(check(write("bag_0.mcap", mcap_), {(dir_ / "missing").string()}), "");
  EXPECT_TRUE(not_a_bag_);
}

TEST_F(BagFileTest, NoDirectoriesMatchNothing)
{
  std::string resolved;
  std::int64_t size = 0;
  bool not_a_bag = false;
  EXPECT_NE(resolve_bag_file(write("bag_0.mcap", mcap_), {}, resolved, size, not_a_bag), "");
  EXPECT_TRUE(not_a_bag);
}

// ---- reading bag_directories from the allowlists file ----
class BagDirectoriesTest : public BagFileTest
{
protected:
  std::vector<std::string> read(const std::string & content, std::string * error)
  {
    return read_bag_directories(write("allowlists.json", content), error);
  }
};

TEST_F(BagDirectoriesTest, ReadsTheRosbagUploadersDirectories)
{
  std::string error = "x";
  const auto directories = read(
    R"({"topics": {"allowlist": []}, "rosbag_uploader": {"bag_directories": ["/a", "/b/c"]}})",
    &error);
  EXPECT_EQ(error, "");
  EXPECT_EQ(directories, (std::vector<std::string>{"/a", "/b/c"}));
}

TEST_F(BagDirectoriesTest, AFileWithoutTheSectionGivesNoneAndNoError)
{
  std::string error = "x";
  EXPECT_TRUE(read(R"({"topics": {"allowlist": []}})", &error).empty());
  EXPECT_EQ(error, "");
}

TEST_F(BagDirectoriesTest, AFileThatCannotBeUsedGivesNoneAndAnError)
{
  std::string error;
  EXPECT_TRUE(read_bag_directories((dir_ / "missing.json").string(), &error).empty());
  EXPECT_NE(error.find("could not open"), std::string::npos) << error;
  EXPECT_TRUE(read("[1]", &error).empty());
  EXPECT_NE(error.find("not a JSON object"), std::string::npos) << error;
  for (const char * bad : {
    R"({"rosbag_uploader": {}})",
    R"({"rosbag_uploader": []})",
    R"({"rosbag_uploader": {"bag_directories": "/a"}})",
    R"({"rosbag_uploader": {"bag_directories": [1]}})",
    R"({"rosbag_uploader": {"bag_directories": ["relative/dir"]}})",
    R"({"rosbag_uploader": {"bag_directories": ["/a"], "allowlist": []}})"})
  {
    error.clear();
    EXPECT_TRUE(read(bad, &error).empty()) << bad;
    EXPECT_NE(error.find("rosbag_uploader"), std::string::npos) << bad << ": " << error;
  }
}

// ---- list_bag_files ----
namespace
{
using aws_iot_bridge::common::BagListing;
using aws_iot_bridge::common::list_bag_files;

constexpr std::time_t kNoon = 1795097751;  // 2026-11-19T14:15:51Z

// Sets \p path's modification time to \p seconds since the epoch.
void touch(const std::string & path, std::time_t seconds)
{
  struct utimbuf times {seconds, seconds};
  ASSERT_EQ(::utime(path.c_str(), &times), 0) << path;
}

std::vector<std::string> paths_of(const BagListing & listing)
{
  std::vector<std::string> paths;
  for (const auto & bag : listing.bags) {
    paths.push_back(bag.bag_path);
  }
  return paths;
}
}  // namespace

class ListBagFilesTest : public BagFileTest
{
protected:
  std::string bag(const std::string & name, std::time_t modified)
  {
    fs::create_directories((dir_ / name).parent_path());
    const std::string path = write(name, mcap_);
    touch(path, modified);
    return path;
  }
  BagListing list(std::vector<std::string> directories = {}, size_t cap = 2000)
  {
    if (directories.empty()) {
      directories.push_back(dir_.string());
    }
    return list_bag_files(directories, cap);
  }
};

TEST_F(ListBagFilesTest, ListsBagsAtAnyDepthNewestFirstWithSizeAndTime)
{
  const std::string old_bag = bag("old.mcap", kNoon - 60);
  const std::string deep = bag("run_1/sub/deep.mcap", kNoon);
  const std::string db3 = write("run_1/mid.db3", sqlite_);
  touch(db3, kNoon - 30);
  const BagListing listing = list();
  EXPECT_FALSE(listing.truncated);
  EXPECT_EQ(paths_of(listing), (std::vector<std::string>{deep, db3, old_bag}));
  ASSERT_EQ(listing.bags.size(), 3u);
  EXPECT_EQ(listing.bags[0].bytes, static_cast<std::int64_t>(mcap_.size()));
  EXPECT_EQ(listing.bags[0].modified, "2026-11-19T14:15:51Z");
  EXPECT_EQ(listing.bags[1].bytes, static_cast<std::int64_t>(sqlite_.size()));
  EXPECT_EQ(listing.bags[2].modified, "2026-11-19T14:14:51Z");
}

TEST_F(ListBagFilesTest, ATieInTimeIsOrderedByPath)
{
  const std::string b = bag("b.mcap", kNoon);
  const std::string a = bag("a.mcap", kNoon);
  EXPECT_EQ(paths_of(list()), (std::vector<std::string>{a, b}));
}

TEST_F(ListBagFilesTest, FilesThatAreNotBagsAreLeftOut)
{
  const std::string good = bag("good.mcap", kNoon);
  write("metadata.yaml", "rosbag2_bagfile_information:\n");
  write("private.pem.key", key_header_);
  write("pretending.mcap", key_header_);
  write("empty.mcap", "");
  EXPECT_EQ(paths_of(list()), (std::vector<std::string>{good}));
}

// A link is judged by its target: one to a bag outside the directories is left
// out, one to a bag inside is listed (once, with the first path found).
TEST_F(ListBagFilesTest, ALinkToAFileOutsideIsLeftOut)
{
  const fs::path outside = dir_.string() + "_outside";
  fs::create_directories(outside);
  std::ofstream(outside / "secret.mcap", std::ios::binary) << mcap_;
  fs::create_directories(dir_ / "bags");
  fs::create_symlink(outside / "secret.mcap", dir_ / "bags" / "link.mcap");
  const std::string inside = bag("bags/real.mcap", kNoon);
  fs::create_symlink(inside, dir_ / "bags" / "zz_link_to_real.mcap");
  const BagListing listing = list({(dir_ / "bags").string()});
  ASSERT_EQ(listing.bags.size(), 1u) << ::testing::PrintToString(paths_of(listing));
  EXPECT_EQ(fs::canonical(listing.bags[0].bag_path), fs::canonical(inside));
  fs::remove_all(outside);
}

TEST_F(ListBagFilesTest, ALinkToADirectoryIsNotFollowed)
{
  const fs::path outside = dir_.string() + "_linked";
  fs::create_directories(outside);
  std::ofstream(outside / "elsewhere.mcap", std::ios::binary) << mcap_;
  touch((outside / "elsewhere.mcap").string(), kNoon - 10);
  fs::create_directories(dir_ / "bags");
  fs::create_directory_symlink(outside, dir_ / "bags" / "linked_dir");
  // Even when the target is inside the directories, it is not walked twice.
  fs::create_directory_symlink(dir_ / "bags", dir_ / "bags" / "loop");
  const std::string inside = bag("bags/inside.mcap", kNoon);
  EXPECT_EQ(
    paths_of(list({(dir_ / "bags").string(), outside.string()})),
    (std::vector<std::string>{inside, (outside / "elsewhere.mcap").string()}));
  EXPECT_EQ(paths_of(list({(dir_ / "bags").string()})), (std::vector<std::string>{inside}));
  fs::remove_all(outside);
}

TEST_F(ListBagFilesTest, ABagUnderTwoListedDirectoriesIsListedOnce)
{
  const std::string nested = bag("run/nested.mcap", kNoon);
  const std::string top = bag("top.mcap", kNoon - 1);
  EXPECT_EQ(
    paths_of(list({(dir_ / "run").string(), dir_.string()})),
    (std::vector<std::string>{nested, top}));
}

TEST_F(ListBagFilesTest, AMissingOrUnreadableDirectoryIsSkipped)
{
  const std::string good = bag("good/a.mcap", kNoon);
  bag("locked/hidden.mcap", kNoon);
  fs::permissions(dir_ / "locked", fs::perms::none);
  const bool root = ::geteuid() == 0;  // root reads it anyway
  const BagListing listing = list(
    {(dir_ / "missing").string(), dir_.string(), "/no/such/directory"});
  fs::permissions(dir_ / "locked", fs::perms::owner_all);
  if (!root) {
    EXPECT_EQ(paths_of(listing), (std::vector<std::string>{good}));
  }
  EXPECT_FALSE(listing.truncated);
}

TEST_F(ListBagFilesTest, NoDirectoriesListNothing)
{
  const BagListing listing = list_bag_files({}, 2000);
  EXPECT_TRUE(listing.bags.empty());
  EXPECT_FALSE(listing.truncated);
}

// At the cap the walk stops: the listing says there were more.
TEST_F(ListBagFilesTest, AtTheCapTheListingIsTruncated)
{
  for (int i = 0; i < 5; ++i) {
    bag("bag_" + std::to_string(i) + ".mcap", kNoon + i);
  }
  const BagListing exact = list({}, 5);
  EXPECT_EQ(exact.bags.size(), 5u);
  EXPECT_FALSE(exact.truncated) << "nothing was left out";
  const BagListing capped = list({}, 3);
  EXPECT_EQ(capped.bags.size(), 3u);
  EXPECT_TRUE(capped.truncated);
}

TEST_F(ListBagFilesTest, ACancelledWalkStops)
{
  bag("a.mcap", kNoon);
  const std::atomic<bool> cancel{true};
  EXPECT_TRUE(list_bag_files({dir_.string()}, 2000, &cancel).bags.empty());
}
