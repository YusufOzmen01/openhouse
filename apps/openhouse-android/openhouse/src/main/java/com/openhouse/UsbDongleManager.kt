package com.openhouse

import android.app.PendingIntent
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.hardware.usb.UsbConstants
import android.hardware.usb.UsbDevice
import android.hardware.usb.UsbDeviceConnection
import android.hardware.usb.UsbEndpoint
import android.hardware.usb.UsbInterface
import android.hardware.usb.UsbManager
import android.os.Build
import android.util.Log
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import java.io.Closeable

sealed class UsbConnectionState {
    object Idle : UsbConnectionState()
    data class DeviceDetected(val deviceName: String, val vid: Int, val pid: Int) : UsbConnectionState()
    data class PermissionRequired(val deviceName: String) : UsbConnectionState()
    data class Connected(val deviceName: String, val serial: String, val interfaceCount: Int) : UsbConnectionState()
    data class Error(val message: String) : UsbConnectionState()
}

class UsbDongleManager(private val context: Context) : Closeable {

    companion object {
        private const val TAG = "UsbDongleManager"
        const val ACTION_USB_PERMISSION = "com.openhouse.USB_PERMISSION"
        const val VALVE_VID = 0x28de // 10462

        val SUPPORTED_PIDS = setOf(
            0x2101, // Valve Watchman wireless dongle
            0x2102, // Valve Watchman dongle v2
            0x2000, // Steam Controller wireless dongle
            0x2300, // Valve Index HMD
            0x2001, // Vive wired controller
            0x2002  // Vive wired tracker
        )

        const val DOORMAN_VID = 0x6767 // openhouse Doorman Dongle (src/transport/usb/doorman_dongle.cpp)
        const val DOORMAN_PID = 0x0727

        fun isLighthouseDevice(device: UsbDevice): Boolean {
            return device.vendorId == VALVE_VID ||
                (device.vendorId == DOORMAN_VID && device.productId == DOORMAN_PID)
        }
    }

    private val usbManager = context.getSystemService(Context.USB_SERVICE) as UsbManager
    private val openConnections = mutableMapOf<Int, UsbDeviceConnection>() // fd -> connection

    private val _connectionState = MutableStateFlow<UsbConnectionState>(UsbConnectionState.Idle)
    val connectionState: StateFlow<UsbConnectionState> = _connectionState.asStateFlow()

    private val usbReceiver = object : BroadcastReceiver() {
        override fun onReceive(ctx: Context, intent: Intent) {
            when (intent.action) {
                ACTION_USB_PERMISSION -> {
                    synchronized(this) {
                        val device: UsbDevice? = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                            intent.getParcelableExtra(UsbManager.EXTRA_DEVICE, UsbDevice::class.java)
                        } else {
                            @Suppress("DEPRECATION")
                            intent.getParcelableExtra(UsbManager.EXTRA_DEVICE)
                        }

                        val granted = intent.getBooleanExtra(UsbManager.EXTRA_PERMISSION_GRANTED, false)
                        if (device != null && isLighthouseDevice(device)) {
                            if (granted) {
                                Log.i(TAG, "USB permission granted for ${device.deviceName}")
                                attachDevice(device)
                            } else {
                                Log.w(TAG, "USB permission denied for ${device.deviceName}")
                                _connectionState.value = UsbConnectionState.Error("USB permission denied")
                            }
                        }
                    }
                }
                UsbManager.ACTION_USB_DEVICE_ATTACHED -> {
                    val device: UsbDevice? = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                        intent.getParcelableExtra(UsbManager.EXTRA_DEVICE, UsbDevice::class.java)
                    } else {
                        @Suppress("DEPRECATION")
                        intent.getParcelableExtra(UsbManager.EXTRA_DEVICE)
                    }
                    if (device != null && isLighthouseDevice(device)) {
                        Log.i(TAG, "Lighthouse USB device attached: ${device.deviceName}")
                        checkAndAttach(device)
                    }
                }
                UsbManager.ACTION_USB_DEVICE_DETACHED -> {
                    val device: UsbDevice? = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                        intent.getParcelableExtra(UsbManager.EXTRA_DEVICE, UsbDevice::class.java)
                    } else {
                        @Suppress("DEPRECATION")
                        intent.getParcelableExtra(UsbManager.EXTRA_DEVICE)
                    }
                    if (device != null && isLighthouseDevice(device)) {
                        Log.i(TAG, "Lighthouse USB device detached: ${device.deviceName}")
                        detachDevice(device)
                    }
                }
            }
        }
    }

    init {
        val filter = IntentFilter().apply {
            addAction(ACTION_USB_PERMISSION)
            addAction(UsbManager.ACTION_USB_DEVICE_ATTACHED)
            addAction(UsbManager.ACTION_USB_DEVICE_DETACHED)
        }
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            context.registerReceiver(usbReceiver, filter, Context.RECEIVER_NOT_EXPORTED)
        } else {
            context.registerReceiver(usbReceiver, filter)
        }
    }

    fun scanDevices(): List<UsbDevice> {
        val matching = mutableListOf<UsbDevice>()
        for ((_, device) in usbManager.deviceList) {
            if (isLighthouseDevice(device)) {
                matching.add(device)
                checkAndAttach(device)
            }
        }
        return matching
    }

    fun requestPermission(device: UsbDevice) {
        val flags = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
            PendingIntent.FLAG_MUTABLE
        } else {
            0
        }
        val intent = Intent(ACTION_USB_PERMISSION).apply {
            setPackage(context.packageName)
        }
        val permissionIntent = PendingIntent.getBroadcast(
            context, 0, intent, flags
        )
        usbManager.requestPermission(device, permissionIntent)
        _connectionState.value = UsbConnectionState.PermissionRequired(device.deviceName)
    }

    private fun checkAndAttach(device: UsbDevice) {
        _connectionState.value = UsbConnectionState.DeviceDetected(device.deviceName, device.vendorId, device.productId)
        if (usbManager.hasPermission(device)) {
            attachDevice(device)
        } else {
            requestPermission(device)
        }
    }

    private fun attachDevice(device: UsbDevice) {
        try {
            val connection = usbManager.openDevice(device)
            if (connection == null) {
                Log.e(TAG, "Failed to open UsbDeviceConnection for ${device.deviceName}")
                _connectionState.value = UsbConnectionState.Error("Cannot open device connection")
                return
            }

            val fd = connection.fileDescriptor
            val serial = device.serialNumber ?: "LHR-${Integer.toHexString(device.deviceId)}"
            var registeredCount = 0

            // Register each interface
            for (i in 0 until device.interfaceCount) {
                val iface = device.getInterface(i)
                var epIn = -1
                var epOut = -1

                for (e in 0 until iface.endpointCount) {
                    val ep = iface.getEndpoint(e)
                    if (ep.direction == UsbConstants.USB_DIR_IN && ep.type == UsbConstants.USB_ENDPOINT_XFER_INT) {
                        epIn = ep.address
                    } else if (ep.direction == UsbConstants.USB_DIR_OUT) {
                        epOut = ep.address
                    }
                }

                // If no interrupt IN, check for bulk IN
                if (epIn == -1) {
                    for (e in 0 until iface.endpointCount) {
                        val ep = iface.getEndpoint(e)
                        if (ep.direction == UsbConstants.USB_DIR_IN) {
                            epIn = ep.address
                            break
                        }
                    }
                }

                // Claim interface and detach kernel driver if necessary
                val claimed = connection.claimInterface(iface, true)
                Log.d(TAG, "Claimed iface ${iface.id}: $claimed")

                LighthouseSession.registerUsbDevice(
                    fd, device.vendorId, device.productId, iface.id, serial, epIn, epOut
                )
                registeredCount++
            }

            openConnections[fd] = connection
            _connectionState.value = UsbConnectionState.Connected(
                deviceName = device.deviceName,
                serial = serial,
                interfaceCount = registeredCount
            )
            Log.i(TAG, "Successfully registered USB device $serial (fd=$fd, ifaces=$registeredCount)")

        } catch (e: Exception) {
            Log.e(TAG, "Error attaching USB device", e)
            _connectionState.value = UsbConnectionState.Error("Attach error: ${e.message}")
        }
    }

    private fun detachDevice(device: UsbDevice) {
        // Iterate through open connections to find matching fd
        val toRemove = mutableListOf<Int>()
        for ((fd, connection) in openConnections) {
            LighthouseSession.unregisterUsbDevice(fd)
            connection.close()
            toRemove.add(fd)
        }
        for (fd in toRemove) {
            openConnections.remove(fd)
        }
        _connectionState.value = UsbConnectionState.Idle
    }

    override fun close() {
        try {
            context.unregisterReceiver(usbReceiver)
        } catch (_: Exception) {}

        for ((fd, connection) in openConnections) {
            LighthouseSession.unregisterUsbDevice(fd)
            connection.close()
        }
        openConnections.clear()
        LighthouseSession.clearUsbDevices()
    }
}

