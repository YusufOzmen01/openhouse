#include "hid_android.h"
#include <hidapi/hidapi.h>

#include <linux/usbdevice_fs.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <errno.h>
#include <android/log.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <deque>
#include <map>
#include <mutex>
#include <poll.h>
#include <string>
#include <vector>

#define TAG "OpenHouseHidAndroid"
#define LOGD(...) __android_log_print(ANDROID_LOG_DEBUG, TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, TAG, __VA_ARGS__)

namespace {

struct RegisteredDevice {
  int fd = -1;
  uint16_t vid = 0;
  uint16_t pid = 0;
  int iface = 0;
  std::string serial;
  std::string path;
  int epIn = -1;
  int epOut = -1;
  uint16_t release = 0;  // bcdDevice (openhouse reads a Doorman Dongle's firmware version from it)
};

std::mutex g_mutex;
std::map<std::string, RegisteredDevice> g_registeredDevices; // path -> device
std::wstring g_lastError = L"Success";

// Helper to convert std::string to std::wstring
std::wstring ToWString(const std::string& str) {
  if (str.empty()) return L"";
  std::vector<wchar_t> buf(str.size() + 1);
  size_t count = mbstowcs(buf.data(), str.c_str(), str.size());
  if (count == static_cast<size_t>(-1)) return L"";
  return std::wstring(buf.data(), count);
}

// Convert wchar_t to wchar_t* copy
wchar_t* WcsDup(const std::wstring& str) {
  if (str.empty()) return nullptr;
  wchar_t* copy = static_cast<wchar_t*>(std::malloc((str.size() + 1) * sizeof(wchar_t)));
  if (!copy) return nullptr;
  std::wcscpy(copy, str.c_str());
  return copy;
}

} // namespace

constexpr int kUrbCount = 32;
constexpr int kUrbBufSize = 64;

struct QueuedPacket {
  uint8_t data[kUrbBufSize]{};
  uint8_t len = 0;
};

struct AsyncUrb {
  uint8_t buffer[kUrbBufSize]{};
  bool in_flight = false;
  hid_device_* dev = nullptr;
  struct usbdevfs_urb urb{};
};

struct hid_device_ {
  int fd = -1;
  int iface = 0;
  int epIn = -1;
  int epOut = -1;
  int nonblocking = 0;
  std::string path;
  std::wstring lastError = L"Success";

  bool async_started = false;
  bool closing = false;
  std::mutex queueMutex;
  std::deque<QueuedPacket> queue;
  AsyncUrb urbs[kUrbCount];
};

namespace {

std::mutex g_urbMutex;

void ReapCompleted(int fd) {
  std::lock_guard<std::mutex> lock(g_urbMutex);
  int maxReaps = kUrbCount * 8;
  while (maxReaps-- > 0) {
    struct usbdevfs_urb* purb = nullptr;
    int ret = ioctl(fd, USBDEVFS_REAPURBNDELAY, &purb);
    if (ret < 0) {
      break;
    }
    if (!purb || !purb->usercontext) continue;
    AsyncUrb* a = static_cast<AsyncUrb*>(purb->usercontext);
    a->in_flight = false;
    hid_device_* dev = a->dev;
    if (purb->status == 0 && purb->actual_length > 0 && dev && !dev->closing) {
      std::lock_guard<std::mutex> qlock(dev->queueMutex);
      if (dev->queue.size() < 1024) {
        QueuedPacket qp;
        qp.len = static_cast<uint8_t>(std::min<int>(purb->actual_length, kUrbBufSize));
        std::memcpy(qp.data, a->buffer, qp.len);
        dev->queue.push_back(qp);
      }
    } else if (purb->status < 0) {
      if (purb->status == -EPIPE && dev && dev->fd >= 0) {
        int ep = dev->epIn;
        ioctl(dev->fd, USBDEVFS_CLEAR_HALT, &ep);
      } else if (purb->status == -ENOENT || purb->status == -ECONNRESET || purb->status == -ESHUTDOWN) {
        continue;
      }
    }
    if (dev && !dev->closing && dev->fd >= 0) {
      a->urb.actual_length = 0;
      a->urb.status = 0;
      a->urb.error_count = 0;
      if (ioctl(fd, USBDEVFS_SUBMITURB, &a->urb) == 0) {
        a->in_flight = true;
      } else {
        if (errno != ESHUTDOWN && errno != ENODEV) {
          LOGE("ReapCompleted: resubmit failed for ep 0x%02x: %s", dev->epIn, strerror(errno));
        }
      }
    }
  }
}

void EnsureAsync(hid_device_* dev) {
  if (!dev || dev->fd < 0 || dev->epIn < 0 || dev->async_started || dev->closing) return;
  std::lock_guard<std::mutex> lock(g_urbMutex);
  if (dev->async_started) return;
  dev->async_started = true;
  for (int i = 0; i < kUrbCount; ++i) {
    AsyncUrb& a = dev->urbs[i];
    a.dev = dev;
    a.in_flight = false;
    std::memset(&a.urb, 0, sizeof(a.urb));
    a.urb.type = USBDEVFS_URB_TYPE_INTERRUPT;
    a.urb.endpoint = static_cast<unsigned char>(dev->epIn);
    a.urb.buffer = a.buffer;
    a.urb.buffer_length = kUrbBufSize;
    a.urb.usercontext = &a;
    int ret = ioctl(dev->fd, USBDEVFS_SUBMITURB, &a.urb);
    if (ret < 0 && errno == EINVAL) {
      a.urb.type = USBDEVFS_URB_TYPE_BULK;
      ret = ioctl(dev->fd, USBDEVFS_SUBMITURB, &a.urb);
    }
    if (ret == 0) {
      a.in_flight = true;
    } else {
      LOGE("Failed to submit URB %d for fd %d ep 0x%02x: %s", i, dev->fd, dev->epIn, strerror(errno));
    }
  }
}

} // namespace

// C API for Android USB device registration
extern "C" {

void hid_android_register_device(int fd, uint16_t vid, uint16_t pid, int iface, const char* serial, int epIn, int epOut) {
  std::lock_guard<std::mutex> lock(g_mutex);
  RegisteredDevice dev;
  dev.fd = fd;
  dev.vid = vid;
  dev.pid = pid;
  dev.iface = iface;
  dev.serial = serial ? serial : "";
  // Format consistent unique path: android://<fd>/<vid>:<pid>/<iface>
  dev.path = "android://" + std::to_string(fd) + "/" + std::to_string(vid) + ":" + std::to_string(pid) + "/" + std::to_string(iface);
  dev.epIn = epIn;
  dev.epOut = epOut;
  // A usbdevfs descriptor reads back the device's descriptors, the device descriptor first.
  unsigned char desc[18];
  if (pread(fd, desc, sizeof desc, 0) == static_cast<ssize_t>(sizeof desc) && desc[1] == 0x01) {
    dev.release = static_cast<uint16_t>(desc[12] | (desc[13] << 8));
  }

  // Claim interface (detach kernel driver if busy)
  int ifaceClaim = iface;
  bool claimed = (ioctl(fd, USBDEVFS_CLAIMINTERFACE, &ifaceClaim) == 0);
  if (!claimed && errno == EBUSY) {
    struct usbdevfs_ioctl disconnect_cmd{};
    disconnect_cmd.ifno = iface;
    disconnect_cmd.ioctl_code = USBDEVFS_DISCONNECT;
    disconnect_cmd.data = nullptr;
    if (ioctl(fd, USBDEVFS_IOCTL, &disconnect_cmd) == 0) {
      LOGD("Detached kernel driver for fd %d, iface %d", fd, iface);
    }
    claimed = (ioctl(fd, USBDEVFS_CLAIMINTERFACE, &ifaceClaim) == 0);
  }
  if (!claimed) {
    LOGE("USBDEVFS_CLAIMINTERFACE failed for fd %d, iface %d: %s — skipping registration",
         fd, iface, strerror(errno));
    return;
  }

  // Remove any stale registration from a previously opened fd for the same physical interface.
  for (auto it = g_registeredDevices.begin(); it != g_registeredDevices.end(); ) {
    if (it->second.fd != fd &&
        it->second.vid == vid &&
        it->second.pid == pid &&
        it->second.iface == iface &&
        !dev.serial.empty() &&
        it->second.serial == dev.serial) {
      LOGD("Replacing stale registration path %s (fd %d) with fd %d",
           it->first.c_str(), it->second.fd, fd);
      it = g_registeredDevices.erase(it);
    } else {
      ++it;
    }
  }

  g_registeredDevices[dev.path] = dev;
  LOGD("Registered Android USB device: fd=%d, vid=%04x, pid=%04x, rel=%04x, iface=%d, serial=%s, epIn=%02x, epOut=%02x, path=%s",
       fd, vid, pid, dev.release, iface, dev.serial.c_str(), epIn, epOut, dev.path.c_str());
}

void hid_android_unregister_device(int fd) {
  std::lock_guard<std::mutex> lock(g_mutex);
  for (auto it = g_registeredDevices.begin(); it != g_registeredDevices.end(); ) {
    if (it->second.fd == fd) {
      int iface = it->second.iface;
      ioctl(fd, USBDEVFS_RELEASEINTERFACE, &iface);
      it = g_registeredDevices.erase(it);
    } else {
      ++it;
    }
  }
  LOGD("Unregistered Android USB device: fd=%d", fd);
}

void hid_android_clear_devices() {
  std::lock_guard<std::mutex> lock(g_mutex);
  for (const auto& [path, dev] : g_registeredDevices) {
    int iface = dev.iface;
    ioctl(dev.fd, USBDEVFS_RELEASEINTERFACE, &iface);
  }
  g_registeredDevices.clear();
}

// ---------------------------------------------------------------- hidapi standard functions

int HID_API_EXPORT HID_API_CALL hid_init(void) {
  return 0;
}

int HID_API_EXPORT HID_API_CALL hid_exit(void) {
  return 0;
}

struct hid_device_info HID_API_EXPORT * HID_API_CALL hid_enumerate(unsigned short vendor_id, unsigned short product_id) {
  std::lock_guard<std::mutex> lock(g_mutex);
  struct hid_device_info* root = nullptr;
  struct hid_device_info* cur = nullptr;

  for (const auto& [fd, dev] : g_registeredDevices) {
    if ((vendor_id == 0 || dev.vid == vendor_id) &&
        (product_id == 0 || dev.pid == product_id)) {
      auto* info = static_cast<struct hid_device_info*>(std::calloc(1, sizeof(struct hid_device_info)));
      if (!info) continue;

      info->path = strdup(dev.path.c_str());
      info->vendor_id = dev.vid;
      info->product_id = dev.pid;
      info->serial_number = WcsDup(ToWString(dev.serial));
      info->release_number = dev.release;
      if (dev.vid == 0x6767 && dev.pid == 0x0727) {
        info->manufacturer_string = WcsDup(L"OpenHouse");
        info->product_string = WcsDup(L"Doorman Dongle");
      } else {
        info->manufacturer_string = WcsDup(L"Valve");
        info->product_string = WcsDup(L"Lighthouse Device");
      }
      info->interface_number = dev.iface;
      info->bus_type = HID_API_BUS_USB;

      if (!root) {
        root = info;
      } else {
        cur->next = info;
      }
      cur = info;
    }
  }

  return root;
}

void HID_API_EXPORT HID_API_CALL hid_free_enumeration(struct hid_device_info *devs) {
  while (devs) {
    struct hid_device_info* next = devs->next;
    std::free(devs->path);
    std::free(devs->serial_number);
    std::free(devs->manufacturer_string);
    std::free(devs->product_string);
    std::free(devs);
    devs = next;
  }
}

HID_API_EXPORT hid_device * HID_API_CALL hid_open(unsigned short vendor_id, unsigned short product_id, const wchar_t *serial_number) {
  std::lock_guard<std::mutex> lock(g_mutex);
  for (const auto& [path, dev] : g_registeredDevices) {
    if (dev.vid == vendor_id && dev.pid == product_id) {
      if (!serial_number || ToWString(dev.serial) == serial_number) {
        auto* h = new hid_device();
        h->fd = dev.fd;
        h->iface = dev.iface;
        h->epIn = dev.epIn;
        h->epOut = dev.epOut;
        h->nonblocking = 0;
        h->path = dev.path;
        return h;
      }
    }
  }
  return nullptr;
}

HID_API_EXPORT hid_device * HID_API_CALL hid_open_path(const char *path) {
  if (!path) return nullptr;
  std::lock_guard<std::mutex> lock(g_mutex);

  auto it = g_registeredDevices.find(path);
  if (it != g_registeredDevices.end()) {
    const auto& dev = it->second;
    auto* h = new hid_device();
    h->fd = dev.fd;
    h->iface = dev.iface;
    h->epIn = dev.epIn;
    h->epOut = dev.epOut;
    h->nonblocking = 0;
    h->path = dev.path;
    LOGD("hid_open_path opened: %s (fd=%d, iface=%d, epIn=0x%02x, epOut=0x%02x)",
         path, h->fd, h->iface, h->epIn, h->epOut);
    return h;
  }
  LOGE("hid_open_path failed for path: %s", path);
  return nullptr;
}

int HID_API_EXPORT HID_API_CALL hid_set_nonblocking(hid_device *dev, int nonblock) {
  if (!dev) return -1;
  dev->nonblocking = nonblock;
  return 0;
}

int HID_API_EXPORT HID_API_CALL hid_get_feature_report(hid_device *dev, unsigned char *data, size_t length) {
  if (!dev || dev->fd < 0 || !data || length == 0) return -1;

  int skipped_report_id = 0;
  uint8_t report_number = data[0];

  if (report_number == 0x0) {
    /* Offset the return buffer by 1, so that the report ID will remain in byte 0. */
    data++;
    length--;
    skipped_report_id = 1;
  }

  struct usbdevfs_ctrltransfer ctrl{};
  // USB_DIR_IN (0x80) | USB_TYPE_CLASS (0x20) | USB_RECIP_INTERFACE (0x01)
  ctrl.bRequestType = 0xA1;
  ctrl.bRequest = 0x01; // HID_GET_REPORT
  ctrl.wValue = static_cast<uint16_t>((0x03 << 8) | report_number); // (HID_REPORT_TYPE_FEATURE << 8) | report_number
  ctrl.wIndex = static_cast<uint16_t>(dev->iface);
  ctrl.wLength = static_cast<uint16_t>(length);
  ctrl.timeout = 1000;
  ctrl.data = data;

  int ret = ioctl(dev->fd, USBDEVFS_CONTROL, &ctrl);
  if (ret < 0) {
    if (errno != EPIPE) {
      LOGE("hid_get_feature_report failed (fd %d, iface %d, report 0x%02x): %s",
           dev->fd, dev->iface, report_number, strerror(errno));
    }
    return -1;
  }
  if (skipped_report_id) {
    ret++;
  }
  return ret;
}

int HID_API_EXPORT HID_API_CALL hid_send_feature_report(hid_device *dev, const unsigned char *data, size_t length) {
  if (!dev || dev->fd < 0 || !data || length == 0) return -1;

  int skipped_report_id = 0;
  uint8_t report_number = data[0];

  if (report_number == 0x0) {
    data++;
    length--;
    skipped_report_id = 1;
  }

  struct usbdevfs_ctrltransfer ctrl{};
  // USB_DIR_OUT (0x00) | USB_TYPE_CLASS (0x20) | USB_RECIP_INTERFACE (0x01)
  ctrl.bRequestType = 0x21;
  ctrl.bRequest = 0x09; // HID_SET_REPORT
  ctrl.wValue = static_cast<uint16_t>((0x03 << 8) | report_number);
  ctrl.wIndex = static_cast<uint16_t>(dev->iface);
  ctrl.wLength = static_cast<uint16_t>(length);
  ctrl.timeout = 1000;
  ctrl.data = const_cast<unsigned char*>(data);

  int ret = ioctl(dev->fd, USBDEVFS_CONTROL, &ctrl);
  if (ret < 0) {
    if (errno != EPIPE) {
      LOGE("hid_send_feature_report failed (fd %d, iface %d, report 0x%02x): %s",
           dev->fd, dev->iface, report_number, strerror(errno));
    }
    return -1;
  }
  if (skipped_report_id) {
    ret++;
  }
  return ret;
}

int HID_API_EXPORT HID_API_CALL hid_read_timeout(hid_device *dev, unsigned char *data, size_t length, int milliseconds) {
  if (!dev || dev->fd < 0 || !data || length == 0) return -1;
  if (dev->epIn < 0) return -1;

  EnsureAsync(dev);

  // 1. Fast path: pop directly from RAM queue if available (zero syscalls, ~5 ns)
  {
    std::lock_guard<std::mutex> lock(dev->queueMutex);
    if (!dev->queue.empty()) {
      const auto& pkt = dev->queue.front();
      size_t toCopy = std::min(length, static_cast<size_t>(pkt.len));
      std::memcpy(data, pkt.data, toCopy);
      dev->queue.pop_front();
      return static_cast<int>(toCopy);
    }
  }

  // 2. Queue was empty: reap completed URBs from kernel
  ReapCompleted(dev->fd);

  {
    std::lock_guard<std::mutex> lock(dev->queueMutex);
    if (!dev->queue.empty()) {
      const auto& pkt = dev->queue.front();
      size_t toCopy = std::min(length, static_cast<size_t>(pkt.len));
      std::memcpy(data, pkt.data, toCopy);
      dev->queue.pop_front();
      return static_cast<int>(toCopy);
    }
  }

  // If non-blocking or 0ms requested, return immediately with zero delay
  if (dev->nonblocking || milliseconds == 0) {
    return 0;
  }

  struct pollfd pfd{};
  pfd.fd = dev->fd;
  pfd.events = POLLOUT | POLLWRNORM | POLLIN;
  int pollTimeout = milliseconds < 0 ? -1 : milliseconds;
  int pret = poll(&pfd, 1, pollTimeout);
  if (pret > 0) {
    ReapCompleted(dev->fd);
    std::lock_guard<std::mutex> lock(dev->queueMutex);
    if (!dev->queue.empty()) {
      const auto& pkt = dev->queue.front();
      size_t toCopy = std::min(length, static_cast<size_t>(pkt.len));
      std::memcpy(data, pkt.data, toCopy);
      dev->queue.pop_front();
      return static_cast<int>(toCopy);
    }
  } else if (pret < 0 && errno != EINTR && errno != EAGAIN) {
    LOGE("poll failed on fd %d: %s", dev->fd, strerror(errno));
    return -1;
  }

  return 0;
}

int HID_API_EXPORT HID_API_CALL hid_read(hid_device *dev, unsigned char *data, size_t length) {
  if (!dev) return -1;
  return hid_read_timeout(dev, data, length, dev->nonblocking ? 0 : 100);
}

int HID_API_EXPORT HID_API_CALL hid_write(hid_device *dev, const unsigned char *data, size_t length) {
  if (!dev || dev->fd < 0 || !data || length == 0) return -1;
  if (dev->epOut < 0) {
    // If no interrupt OUT endpoint, fallback to SET_REPORT over control endpoint
    return hid_send_feature_report(dev, data, length);
  }

  // If the device uses report ID 0 (no numbered reports), the HID standard specifies
  // that data[0] is 0x00 and must be stripped before sending over the USB interrupt OUT endpoint.
  const unsigned char* pData = data;
  size_t writeLen = length;
  if (data[0] == 0x00 && length > 1) {
    pData++;
    writeLen--;
  }

  struct usbdevfs_bulktransfer bulk{};
  bulk.ep = static_cast<unsigned int>(dev->epOut);
  bulk.len = static_cast<unsigned int>(writeLen);
  bulk.timeout = 1000;
  bulk.data = const_cast<unsigned char*>(pData);

  int ret = ioctl(dev->fd, USBDEVFS_BULK, &bulk);
  if (ret < 0) {
    LOGE("hid_write bulk ioctl failed (fd %d, ep 0x%02x, len %zu): %s",
         dev->fd, dev->epOut, writeLen, strerror(errno));
    return -1;
  }
  return static_cast<int>(length);
}

void HID_API_EXPORT HID_API_CALL hid_close(hid_device *dev) {
  if (dev) {
    dev->closing = true;
    {
      std::lock_guard<std::mutex> lock(g_urbMutex);
      for (int i = 0; i < kUrbCount; ++i) {
        if (dev->urbs[i].in_flight) {
          ioctl(dev->fd, USBDEVFS_DISCARDURB, &dev->urbs[i].urb);
        }
      }
    }
    ReapCompleted(dev->fd);
    delete dev;
  }
}

const wchar_t HID_API_EXPORT * HID_API_CALL hid_error(hid_device *dev) {
  if (dev) return dev->lastError.c_str();
  return g_lastError.c_str();
}

} // extern "C"

