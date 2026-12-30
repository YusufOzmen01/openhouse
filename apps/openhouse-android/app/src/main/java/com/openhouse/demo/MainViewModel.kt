package com.openhouse.demo

import android.app.Application
import android.net.Uri
import android.util.Log
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import com.openhouse.LighthouseManager
import com.openhouse.TrackingMode
import com.openhouse.UsbConnectionState
import com.openhouse.model.SessionEvent
import com.openhouse.model.SessionSnapshot
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.flow.*
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import java.io.File

class MainViewModel(application: Application) : AndroidViewModel(application) {

    companion object {
        private const val TAG = "MainViewModel"
        private const val REPLAY_FILE = "replay.lhraw"
    }

    private val manager = LighthouseManager(application)

    val usbState: StateFlow<UsbConnectionState> = manager.usbDongleManager.connectionState
    val snapshot: StateFlow<SessionSnapshot?> = manager.snapshot
    val isRunning: StateFlow<Boolean> = manager.isRunning

    private val _trackingMode = MutableStateFlow(TrackingMode.LIVE_USB)
    val trackingMode: StateFlow<TrackingMode> = _trackingMode.asStateFlow()

    private val _events = MutableStateFlow<List<SessionEvent>>(emptyList())
    val events: StateFlow<List<SessionEvent>> = _events.asStateFlow()

    init {
        viewModelScope.launch {
            manager.events.collect { newEvent ->
                _events.update { current ->
                    val updated = current + newEvent
                    if (updated.size > 200) updated.drop(updated.size - 200) else updated
                }
            }
        }

        // Initial scan for USB dongles
        manager.usbDongleManager.scanDevices()
    }

    fun setTrackingMode(mode: TrackingMode) {
        if (!isRunning.value) {
            _trackingMode.value = mode
        }
    }

    fun resetRoom() {
        manager.resetRoom()
    }

    fun toggleSession() {
        if (isRunning.value) {
            manager.stopSession()
        } else if (_trackingMode.value == TrackingMode.LIVE_USB) {
            val res = manager.startUsbSession()
            if (res.isFailure) {
                Log.e(TAG, "Failed to start live USB session: ${res.exceptionOrNull()?.message}")
            }
        }
    }

    fun requestUsbPermission() {
        manager.usbDongleManager.scanDevices()
    }

    /** Copies the picked recording into the cache (the native side needs a file path) and replays it. */
    fun startReplay(uri: Uri) {
        viewModelScope.launch {
            val file = withContext(Dispatchers.IO) {
                try {
                    val out = File(getApplication<Application>().cacheDir, REPLAY_FILE)
                    getApplication<Application>().contentResolver.openInputStream(uri)?.use { input ->
                        out.outputStream().use { input.copyTo(it) }
                    } ?: return@withContext null
                    out
                } catch (e: Exception) {
                    Log.e(TAG, "Failed to copy recording", e)
                    null
                }
            } ?: return@launch
            val res = manager.startReplaySession(file.absolutePath)
            if (res.isFailure) {
                Log.e(TAG, "Failed to start replay session: ${res.exceptionOrNull()?.message}")
            }
        }
    }

    override fun onCleared() {
        super.onCleared()
        manager.close()
    }
}
