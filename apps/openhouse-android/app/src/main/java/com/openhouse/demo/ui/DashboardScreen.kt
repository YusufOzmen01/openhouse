package com.openhouse.demo.ui

import androidx.compose.foundation.layout.*
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.PlayArrow
import androidx.compose.material.icons.filled.Stop
import androidx.compose.material3.*
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.openhouse.TrackingMode
import com.openhouse.UsbConnectionState
import com.openhouse.model.SessionEvent
import com.openhouse.model.SessionSnapshot

@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun DashboardScreen(
    isRunning: Boolean,
    trackingMode: TrackingMode,
    usbState: UsbConnectionState,
    snapshot: SessionSnapshot?,
    events: List<SessionEvent>,
    onToggleSession: () -> Unit,
    onSelectMode: (TrackingMode) -> Unit,
    onGrantUsbPermission: () -> Unit,
    onResetRoom: () -> Unit,
    modifier: Modifier = Modifier
) {
    Scaffold(
        topBar = {
            TopAppBar(
                title = {
                    Text(
                        text = "OpenHouse Lighthouse",
                        fontWeight = FontWeight.Bold
                    )
                },
                colors = TopAppBarDefaults.topAppBarColors(
                    containerColor = MaterialTheme.colorScheme.background,
                    titleContentColor = MaterialTheme.colorScheme.onBackground
                )
            )
        },
        containerColor = MaterialTheme.colorScheme.background,
        modifier = modifier
    ) { paddingValues ->
        LazyColumn(
            modifier = Modifier
                .fillMaxSize()
                .padding(paddingValues)
                .padding(horizontal = 16.dp),
            verticalArrangement = Arrangement.spacedBy(16.dp)
        ) {
            // Mode Selector & Control Card
            item {
                Card(
                    modifier = Modifier.fillMaxWidth(),
                    shape = MaterialTheme.shapes.medium,
                    colors = CardDefaults.cardColors(containerColor = MaterialTheme.colorScheme.surface)
                ) {
                    Column(modifier = Modifier.padding(16.dp)) {
                        Text(
                            text = "Operation Mode",
                            style = MaterialTheme.typography.titleSmall,
                            color = MaterialTheme.colorScheme.onSurfaceVariant
                        )
                        Spacer(modifier = Modifier.height(8.dp))

                        Row(
                            modifier = Modifier.fillMaxWidth(),
                            horizontalArrangement = Arrangement.spacedBy(6.dp)
                        ) {
                            FilterChip(
                                selected = trackingMode == TrackingMode.LIVE_USB,
                                onClick = { if (!isRunning) onSelectMode(TrackingMode.LIVE_USB) },
                                label = { Text("USB Dongle", fontSize = 12.sp) },
                                enabled = !isRunning,
                                modifier = Modifier.weight(1f)
                            )
                            FilterChip(
                                selected = trackingMode == TrackingMode.DEMO_REPLAY,
                                onClick = { if (!isRunning) onSelectMode(TrackingMode.DEMO_REPLAY) },
                                label = { Text("Replay Recording", fontSize = 12.sp) },
                                enabled = !isRunning,
                                modifier = Modifier.weight(1f)
                            )
                        }

                        Spacer(modifier = Modifier.height(16.dp))

                        Button(
                            onClick = onToggleSession,
                            modifier = Modifier.fillMaxWidth(),
                            colors = ButtonDefaults.buttonColors(
                                containerColor = if (isRunning) Color(0xFFC62828) else MaterialTheme.colorScheme.primary
                            )
                        ) {
                            Icon(
                                imageVector = if (isRunning) Icons.Default.Stop else Icons.Default.PlayArrow,
                                contentDescription = if (isRunning) "Stop" else "Start"
                            )
                            Spacer(modifier = Modifier.width(8.dp))
                            Text(
                                text = when {
                                    isRunning -> "Stop Tracking Session"
                                    trackingMode == TrackingMode.DEMO_REPLAY -> "Open Recording (.lhraw) and Replay"
                                    else -> "Start Live USB Tracking"
                                }
                            )
                        }
                    }
                }
            }

            // Mode Specific Configuration Card
            when (trackingMode) {
                TrackingMode.LIVE_USB -> {
                    item {
                        UsbCard(
                            usbState = usbState,
                            onGrantPermission = onGrantUsbPermission
                        )
                    }
                }
                TrackingMode.DEMO_REPLAY -> {
                    // Replay mode has no peripheral config card needed
                }
            }

            // Live 3D view of the poses
            item {
                PoseVisualizer(snapshot = snapshot)
            }

            // Room & Base Stations Card
            item {
                BaseStationCard(
                    roomId = snapshot?.roomId ?: "",
                    bases = snapshot?.bases ?: emptyArray(),
                    onResetRoom = onResetRoom
                )
            }

            // Tracked Devices Section
            val devices = snapshot?.devices ?: emptyArray()
            if (devices.isNotEmpty()) {
                item {
                    Text(
                        text = "Tracked Devices (${devices.size})",
                        style = MaterialTheme.typography.titleMedium,
                        fontWeight = FontWeight.Bold
                    )
                }

                items(devices, key = { it.serial }) { device ->
                    DeviceCard(device = device)
                }
            }

            // Real-Time Event Logs
            item {
                EventLogView(events = events)
            }

            item {
                Spacer(modifier = Modifier.height(24.dp))
            }
        }
    }
}
