#pragma once
#include <cstdint>

#ifdef __cplusplus
extern "C" {
#endif

// Register an Android UsbDevice opened via UsbManager.openDevice()
// fd: file descriptor from connection.getFileDescriptor()
// vid: Vendor ID (e.g. 0x28de)
// pid: Product ID (e.g. 0x2101)
// iface: Interface number
// serial: Device serial number string
// epIn: Interrupt IN endpoint address (e.g. 0x81)
// epOut: Interrupt/Bulk OUT endpoint address (-1 if none)
void hid_android_register_device(int fd, uint16_t vid, uint16_t pid, int iface, const char* serial, int epIn, int epOut);

// Unregister device when unplugged or permission revoked
void hid_android_unregister_device(int fd);

// Clear all registered devices
void hid_android_clear_devices();

#ifdef __cplusplus
}
#endif

