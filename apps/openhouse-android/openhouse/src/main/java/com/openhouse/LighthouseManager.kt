package com.openhouse

import android.content.Context
import android.util.Log
import com.openhouse.model.SessionEvent
import com.openhouse.model.SessionSnapshot
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableSharedFlow
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.SharedFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asSharedFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import java.io.Closeable
import java.io.File

enum class TrackingMode {
    LIVE_USB,
    DEMO_REPLAY
}

class LighthouseManager(private val context: Context) : Closeable {

    companion object {
        private const val TAG = "LighthouseManager"
        private const val POLL_INTERVAL_MS = 8L // ~125 Hz UI polling rate
    }

    val usbDongleManager = UsbDongleManager(context)

    private var activeSession: LighthouseSession? = null
    private var workerJob: Job? = null
    private val scope = CoroutineScope(Dispatchers.Default)

    /**
     * Directly retrieve the latest session snapshot from the active tracking pipeline.
     * Can be safely called from high-frequency render loops (e.g. 120 FPS OpenGL ES).
     */
    fun getSnapshot(): SessionSnapshot? = activeSession?.getSnapshot()

    private val _snapshot = MutableStateFlow<SessionSnapshot?>(null)
    val snapshot: StateFlow<SessionSnapshot?> = _snapshot.asStateFlow()

    private val _events = MutableSharedFlow<SessionEvent>(replay = 50)
    val events: SharedFlow<SessionEvent> = _events.asSharedFlow()

    private val _isRunning = MutableStateFlow(false)
    val isRunning: StateFlow<Boolean> = _isRunning.asStateFlow()

    private val _isReplay = MutableStateFlow(false)
    val isReplay: StateFlow<Boolean> = _isReplay.asStateFlow()

    private val _trackingMode = MutableStateFlow(TrackingMode.DEMO_REPLAY)
    val trackingMode: StateFlow<TrackingMode> = _trackingMode.asStateFlow()

    fun startUsbSession(
        roomMapPath: String? = null,
        saveRoomMap: Boolean = true
    ): Result<Unit> {
        stopSession()

        val defaultRoom = File(context.filesDir, "room.json").absolutePath
        val targetRoom = roomMapPath ?: defaultRoom

        return try {
            val session = LighthouseSession.create(
                replayPath = null,
                roomMapPath = targetRoom,
                saveRoomMap = saveRoomMap,
                steamConfigDir = null,
                configDir = context.filesDir.absolutePath
            )
            val res = session.start()
            if (res.isSuccess) {
                activeSession = session
                _isRunning.value = true
                _isReplay.value = false
                _trackingMode.value = TrackingMode.LIVE_USB
                startPolling(session)
                Result.success(Unit)
            } else {
                session.close()
                res
            }
        } catch (e: Exception) {
            Log.e(TAG, "Failed to start USB session", e)
            Result.failure(e)
        }
    }

    fun startReplaySession(
        replayFilePath: String,
        roomMapPath: String? = null
    ): Result<Unit> {
        stopSession()

        val defaultRoom = File(context.filesDir, "room_replay.json").absolutePath
        val targetRoom = roomMapPath ?: defaultRoom

        return try {
            val session = LighthouseSession.create(
                replayPath = replayFilePath,
                roomMapPath = targetRoom,
                saveRoomMap = false,
                steamConfigDir = null,
                configDir = context.filesDir.absolutePath
            )
            val res = session.start()
            if (res.isSuccess) {
                activeSession = session
                _isRunning.value = true
                _isReplay.value = true
                _trackingMode.value = TrackingMode.DEMO_REPLAY
                startPolling(session)
                Result.success(Unit)
            } else {
                session.close()
                res
            }
        } catch (e: Exception) {
            Log.e(TAG, "Failed to start replay session", e)
            Result.failure(e)
        }
    }

    private fun startPolling(session: LighthouseSession) {
        workerJob?.cancel()
        workerJob = scope.launch {
            try {
                android.os.Process.setThreadPriority(android.os.Process.THREAD_PRIORITY_URGENT_DISPLAY)
            } catch (ignored: Exception) {}

            while (isActive && !session.isFinished) {
                val polled = session.pollEvents()
                for (event in polled) {
                    _events.emit(event)
                }

                val snap = session.getSnapshot()
                if (snap != null) {
                    _snapshot.value = snap
                }

                delay(POLL_INTERVAL_MS)
            }
            _isRunning.value = false
        }
    }

    fun stopSession() {
        workerJob?.cancel()
        workerJob = null

        activeSession?.let {
            it.stop()
            it.close()
        }
        activeSession = null
        _isRunning.value = false
    }

    /**
     * Resets room coordinate space and calibration so the engine can scan and relearn the room.
     * Wipes all learned base station poses, clears keyframes, increments room reset epoch,
     * and clears persisted room cache files from application storage.
     */
    fun resetRoom() {
        activeSession?.let { session ->
            session.resetRoom()
            Log.i(TAG, "Requested room reset on active session")
        } ?: run {
            Log.i(TAG, "No active session; purging saved room cache files")
        }

        // Delete persisted room files so that future sessions also start fresh
        try {
            File(context.filesDir, "room.json").let { if (it.exists()) it.delete() }
            File(context.filesDir, "room_replay.json").let { if (it.exists()) it.delete() }
        } catch (e: Exception) {
            Log.w(TAG, "Failed to clean room map files on reset", e)
        }

        if (activeSession == null) {
            _snapshot.value = null
            scope.launch {
                _events.emit(
                    SessionEvent(
                        typeId = 7, // RoomChanged
                        text = "Room cache cleared; will scan and calibrate room anew on session start",
                        serial = ""
                    )
                )
            }
        }
    }

    override fun close() {
        stopSession()
        usbDongleManager.close()
    }
}
