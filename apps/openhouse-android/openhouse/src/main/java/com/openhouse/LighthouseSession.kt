package com.openhouse

import com.openhouse.model.SessionEvent
import com.openhouse.model.SessionSnapshot
import java.io.Closeable

class LighthouseSession private constructor(private var handle: Long) : Closeable {

    companion object {
        init {
            System.loadLibrary("openhouse_jni")
        }

        @JvmStatic
        fun registerUsbDevice(fd: Int, vid: Int, pid: Int, iface: Int, serial: String, epIn: Int, epOut: Int) {
            nativeRegisterUsbDevice(fd, vid, pid, iface, serial, epIn, epOut)
        }

        @JvmStatic
        fun unregisterUsbDevice(fd: Int) {
            nativeUnregisterUsbDevice(fd)
        }

        @JvmStatic
        fun clearUsbDevices() {
            nativeClearUsbDevices()
        }

        @JvmStatic
        private external fun nativeRegisterUsbDevice(
            fd: Int, vid: Int, pid: Int, iface: Int, serial: String, epIn: Int, epOut: Int
        )

        @JvmStatic
        private external fun nativeUnregisterUsbDevice(fd: Int)

        @JvmStatic
        private external fun nativeClearUsbDevices()

        fun create(
            replayPath: String? = null,
            roomMapPath: String? = null,
            saveRoomMap: Boolean = true,
            steamConfigDir: String? = null,
            configDir: String? = null
        ): LighthouseSession {
            val handle = nativeCreateSession(
                replayPath ?: "",
                roomMapPath ?: "",
                saveRoomMap,
                steamConfigDir ?: "",
                configDir ?: ""
            )
            if (handle == 0L) {
                throw IllegalStateException("Failed to create native LighthouseSession")
            }
            return LighthouseSession(handle)
        }

        @JvmStatic
        private external fun nativeCreateSession(
            replayPath: String,
            roomMapPath: String,
            saveRoomMap: Boolean,
            steamConfigDir: String,
            configDir: String
        ): Long
    }

    private external fun nativeStartSession(handle: Long): String?
    private external fun nativeStopSession(handle: Long)
    private external fun nativeResetRoom(handle: Long)
    private external fun nativeDestroySession(handle: Long)
    private external fun nativeIsFinished(handle: Long): Boolean
    private external fun nativePollEvents(handle: Long): Array<SessionEvent>?
    private external fun nativeGetSnapshot(handle: Long): SessionSnapshot?

    fun start(): Result<Unit> {
        check(handle != 0L) { "Session has been closed" }
        val err = nativeStartSession(handle)
        return if (err == null) {
            Result.success(Unit)
        } else {
            Result.failure(Exception(err))
        }
    }

    fun stop() {
        if (handle != 0L) {
            nativeStopSession(handle)
        }
    }

    /**
     * Resets the room and base station geometry in the native tracking engine.
     * Wipes all learned base station poses, clears keyframes, and relearns the space anew.
     */
    fun resetRoom() {
        if (handle != 0L) {
            nativeResetRoom(handle)
        }
    }

    val isFinished: Boolean
        get() = handle == 0L || nativeIsFinished(handle)

    fun pollEvents(): List<SessionEvent> {
        if (handle == 0L) return emptyList()
        val events = nativePollEvents(handle) ?: return emptyList()
        return events.toList()
    }

    fun getSnapshot(): SessionSnapshot? {
        if (handle == 0L) return null
        return nativeGetSnapshot(handle)
    }

    override fun close() {
        if (handle != 0L) {
            nativeDestroySession(handle)
            handle = 0L
        }
    }
}

