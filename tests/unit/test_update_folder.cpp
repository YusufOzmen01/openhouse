// openhouse::installer::NewUpdateFolder (apps/openhouse-installer/update_folder.hpp).
#include <gtest/gtest.h>

#include <fstream>

#include "../../apps/openhouse-installer/update_folder.hpp"
#include "platform/platform.hpp"

namespace fs = std::filesystem;
using openhouse::installer::NewUpdateFolder;

namespace {
struct UpdateFolder : testing::Test {
  fs::path root = fs::temp_directory_path() / ("lh-test-update-" + std::to_string(lh::platform::ProcessId()));
  std::error_code ec;
  void SetUp() override { fs::remove_all(root, ec); }
  void TearDown() override { fs::remove_all(root, ec); }
  static fs::path Put(const fs::path& file) {
    fs::create_directories(file.parent_path());
    std::ofstream(file) << "x";
    return file;
  }
};

TEST_F(UpdateFolder, IsEmptyAndEarlierOnesAreDeleted) {
  const fs::path first = NewUpdateFolder(root, ec);
  ASSERT_FALSE(ec) << ec.message();
  ASSERT_TRUE(fs::is_directory(first));
  Put(first / "package" / "apps" / "app.exe");
  Put(root / "package" / "apps" / "app.exe");   // where updates were unpacked before
  Put(root / "package.zip");
  const fs::path second = NewUpdateFolder(root, ec);
  ASSERT_FALSE(ec) << ec.message();
  EXPECT_TRUE(fs::is_empty(second));
  EXPECT_EQ(std::distance(fs::directory_iterator(root), fs::directory_iterator()), 1);
}

#ifdef _WIN32
TEST_F(UpdateFolder, IsAnotherOneWhileAnAppRunsFromTheLast) {
  const fs::path last = NewUpdateFolder(root, ec);
  ASSERT_FALSE(ec) << ec.message();
  const fs::path app = Put(last / "package" / "apps" / "app.exe");
  // As a running program's file: readable, not to be written or deleted.
  const HANDLE running = CreateFileW(app.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
  ASSERT_NE(running, INVALID_HANDLE_VALUE);
  const fs::path next = NewUpdateFolder(root, ec);
  EXPECT_FALSE(ec) << ec.message();
  EXPECT_NE(next, last);
  EXPECT_TRUE(fs::is_directory(next) && fs::is_empty(next));
  EXPECT_TRUE(fs::exists(app));
  CloseHandle(running);
  NewUpdateFolder(root, ec);
  EXPECT_FALSE(ec) << ec.message();
  EXPECT_FALSE(fs::exists(app)) << "gone once nothing runs from it";
}
#endif
}  // namespace
