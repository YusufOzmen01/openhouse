package com.openhouse.demo

import android.os.Bundle
import android.widget.Toast
import androidx.activity.ComponentActivity
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.compose.setContent
import androidx.activity.result.contract.ActivityResultContracts
import androidx.activity.viewModels
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import com.openhouse.TrackingMode
import com.openhouse.demo.ui.DashboardScreen
import com.openhouse.demo.ui.OpenHouseTheme

class MainActivity : ComponentActivity() {

    private val viewModel: MainViewModel by viewModels()

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)

        setContent {
            OpenHouseTheme {
                val isRunning by viewModel.isRunning.collectAsState()
                val trackingMode by viewModel.trackingMode.collectAsState()
                val usbState by viewModel.usbState.collectAsState()
                val snapshot by viewModel.snapshot.collectAsState()
                val events by viewModel.events.collectAsState()

                // Replay: pick a recording (.lhraw, from lhcapture or the overlay's Record session).
                val openRecording = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
                    if (uri != null) viewModel.startReplay(uri)
                }

                DashboardScreen(
                    isRunning = isRunning,
                    trackingMode = trackingMode,
                    usbState = usbState,
                    snapshot = snapshot,
                    events = events,
                    onToggleSession = {
                        if (!isRunning && trackingMode == TrackingMode.DEMO_REPLAY) {
                            openRecording.launch(arrayOf("*/*"))
                        } else {
                            viewModel.toggleSession()
                        }
                    },
                    onSelectMode = { viewModel.setTrackingMode(it) },
                    onGrantUsbPermission = { viewModel.requestUsbPermission() },
                    onResetRoom = {
                        viewModel.resetRoom()
                        Toast.makeText(this@MainActivity, "Room reset: relearning base stations", Toast.LENGTH_SHORT).show()
                    }
                )
            }
        }
    }
}
