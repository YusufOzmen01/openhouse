#include <gtest/gtest.h>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <dlfcn.h>
#include <filesystem>
#include <pthread.h>
#include "viewer_report.hpp"

static thread_local bool failLaunch;

extern "C" int pthread_create(pthread_t* thread, const pthread_attr_t* attr,
                              void* (*start)(void*), void* arg) noexcept {
  if (failLaunch) {
    failLaunch = false;
    return EAGAIN;
  }
  return reinterpret_cast<decltype(&pthread_create)>(dlsym(RTLD_NEXT, "pthread_create"))(thread, attr, start, arg);
}

TEST(ViewerReport, RetriesAfterWorkerLaunchFailure) {
  namespace fs = std::filesystem;
  auto home = (fs::temp_directory_path() / "lh-viewer-XXXXXX").string();
  ASSERT_NE(mkdtemp(home.data()), nullptr);
  for (auto key : {"HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "LH_STEAM_ROOT", "LH_STEAM_CONFIG_DIR"})
    ASSERT_EQ(setenv(key, home.c_str(), 1), 0);
  openhouse::viewer::TelemetryClient client(0);
  openhouse::viewer::BugReport report;
  failLaunch = true;
  report.Save(client);
  ASSERT_FALSE(report.Busy());
  EXPECT_EQ(report.Status().find("Bug report failed:"), 0u);
  report.Save(client);
  while (report.Busy()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  const std::string prefix = "Bug report saved: ";
  ASSERT_EQ(report.Status().find(prefix), 0u) << report.Status();
  const fs::path archive = report.Status().substr(prefix.size());
  EXPECT_EQ(archive.extension(), ".zip");
  EXPECT_GT(fs::file_size(archive), 0u);
  fs::remove_all(home);
}
