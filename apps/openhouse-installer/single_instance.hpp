// One installer window. Started again plainly (a menu entry, the dongle manager's button) while one is
// open, it brings that one forward and exits, instead of a second window. Started for a job (--install,
// --update...) it runs anyway: a self-update starts the new installer while the old one is still closing.
#pragma once

#include <string>

#ifdef _WIN32
#include <windows.h>
#else
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#endif

class SingleInstance {
 public:
  SingleInstance() = default;
  SingleInstance(const SingleInstance&) = delete;
  SingleInstance& operator=(const SingleInstance&) = delete;
  ~SingleInstance() {
#ifdef _WIN32
    if (mutex_) CloseHandle(mutex_);
#else
    if (fd_ >= 0) close(fd_);
#endif
  }

  // False: another window is open and was asked to come forward (only when `plain`): exit.
  bool Claim(bool plain) {
#ifdef _WIN32
    mutex_ = CreateMutexW(nullptr, FALSE, L"Local\\openhouse-installer");
    if (!mutex_ || GetLastError() != ERROR_ALREADY_EXISTS || !plain) return true;
    if (HWND other = FindWindowW(nullptr, L"openhouse installer")) {
      if (IsIconic(other)) ShowWindow(other, SW_RESTORE);
      SetForegroundWindow(other);   // allowed: this process was just started by the user, so it's in the foreground
      return false;
    }
    return true;   // its window is gone already (closing): open one
#else
    // An abstract socket (no file to clean up), per user: whoever binds it is the window.
    fd_ = socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd_ < 0) return true;
    sockaddr_un a{};
    const socklen_t len = Address(&a);
    if (bind(fd_, reinterpret_cast<sockaddr*>(&a), len) == 0) return true;
    close(fd_);
    fd_ = -1;
    if (!plain || errno != EADDRINUSE) return true;
    const int s = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (s < 0) return true;
    const bool sent = sendto(s, "show", 4, 0, reinterpret_cast<sockaddr*>(&a), len) == 4;
    close(s);
    return !sent;   // nobody listening (it crashed): open one
#endif
  }

  // Another start asked this window to come forward (polled each frame).
  bool TakeShowRequest() {
#ifdef _WIN32
    return false;   // the other start brings the window forward itself
#else
    if (fd_ < 0) return false;
    char buf[16];
    bool asked = false;
    while (recv(fd_, buf, sizeof buf, 0) > 0) asked = true;
    return asked;
#endif
  }

 private:
#ifdef _WIN32
  HANDLE mutex_ = nullptr;
#else
  int fd_ = -1;
  static socklen_t Address(sockaddr_un* a) {
    a->sun_family = AF_UNIX;
    const std::string name = "openhouse-installer-" + std::to_string(getuid());
    a->sun_path[0] = '\0';
    std::memcpy(a->sun_path + 1, name.data(), name.size());
    return socklen_t(offsetof(sockaddr_un, sun_path) + 1 + name.size());
  }
#endif
};
