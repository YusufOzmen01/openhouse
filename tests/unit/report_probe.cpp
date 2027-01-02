// Run SaveBugReport with one input file in an isolated home.
#include "lh/bug_report.hpp"
#include <cstdio>
#include <cstdlib>
#include <string_view>

static std::string_view fault;
static int reads;
extern "C" size_t __real_fread(void*, size_t, size_t, FILE*);
extern "C" size_t __wrap_fread(void* data, size_t size, size_t count, FILE* in) {
  ++reads;
  // A write-only stream gives fread a real error indicator, unlike EOF.
  if ((fault == "probe" && reads == 1) || (fault == "copy" && reads == 3)) {
    if (!std::freopen("/dev/null", "wb", in)) std::abort();
  }
  return __real_fread(data, size, count, in);
}
extern "C" int __real_fseek(FILE*, long, int);
extern "C" int __wrap_fseek(FILE* in, long offset, int whence) {
  return fault == "seek" ? -1 : __real_fseek(in, offset, whence);
}

int main(int argc, char** argv) {
  if (argc != 3) return 2;
  lh::BugReportOptions options;
  options.recording = argv[1];
  fault = argv[2];
  std::string error;
  auto path = lh::SaveBugReport(options, &error);
  std::puts(path.empty() ? error.c_str() : path.c_str());
  return path.empty() ? 1 : 0;
}
