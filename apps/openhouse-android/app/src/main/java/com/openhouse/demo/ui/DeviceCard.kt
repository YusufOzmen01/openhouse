package com.openhouse.demo.ui

import androidx.compose.foundation.background
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Games
import androidx.compose.material.icons.filled.Headset
import androidx.compose.material.icons.filled.LocationOn
import androidx.compose.material3.*
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import com.openhouse.model.ControllerAxis
import com.openhouse.model.ControllerButton
import com.openhouse.model.DeviceRole
import com.openhouse.model.DeviceSnapshot
import com.openhouse.model.TrackingState
import java.util.Locale

@Composable
fun DeviceCard(
    device: DeviceSnapshot,
    modifier: Modifier = Modifier
) {
    Card(
        modifier = modifier.fillMaxWidth(),
        shape = RoundedCornerShape(12.dp),
        colors = CardDefaults.cardColors(containerColor = MaterialTheme.colorScheme.surface)
    ) {
        Column(modifier = Modifier.padding(16.dp)) {
            Row(
                modifier = Modifier.fillMaxWidth(),
                verticalAlignment = Alignment.CenterVertically
            ) {
                val icon = when (device.role) {
                    DeviceRole.HMD -> Icons.Default.Headset
                    DeviceRole.CONTROLLER -> Icons.Default.Games
                    else -> Icons.Default.LocationOn
                }

                Icon(
                    imageVector = icon,
                    contentDescription = device.role.label,
                    tint = MaterialTheme.colorScheme.primary,
                    modifier = Modifier.size(28.dp)
                )

                Spacer(modifier = Modifier.width(12.dp))

                Column(modifier = Modifier.weight(1f)) {
                    Text(
                        text = "${device.role.label} (${device.serial})",
                        style = MaterialTheme.typography.titleMedium,
                        fontWeight = FontWeight.Bold,
                        color = MaterialTheme.colorScheme.onSurface
                    )
                    if (device.batteryPercent >= 0) {
                        Text(
                            text = "Battery ${device.batteryPercent}%",
                            style = MaterialTheme.typography.labelSmall,
                            color = MaterialTheme.colorScheme.onSurfaceVariant
                        )
                    }
                }

                // State Badge
                val (badgeBg, badgeFg) = when (device.state) {
                    TrackingState.TRACKING -> Pair(Color(0xFF2E7D32), Color.White)
                    TrackingState.COASTING -> Pair(Color(0xFFF57F17), Color.White)
                    TrackingState.LOST -> Pair(Color(0xFFC62828), Color.White)
                    TrackingState.ACQUIRING -> Pair(Color(0xFF1565C0), Color.White)
                    else -> Pair(Color(0xFF424242), Color(0xFFE0E0E0))
                }

                Box(
                    modifier = Modifier
                        .background(badgeBg, RoundedCornerShape(16.dp))
                        .padding(horizontal = 10.dp, vertical = 4.dp)
                ) {
                    Text(
                        text = device.state.label,
                        style = MaterialTheme.typography.labelSmall,
                        color = badgeFg,
                        fontWeight = FontWeight.SemiBold
                    )
                }
            }

            Spacer(modifier = Modifier.height(12.dp))
            HorizontalDivider(color = MaterialTheme.colorScheme.surfaceVariant)
            Spacer(modifier = Modifier.height(12.dp))

            // Coordinates
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.SpaceBetween
            ) {
                Column {
                    Text(
                        text = "Position (meters)",
                        style = MaterialTheme.typography.labelMedium,
                        color = MaterialTheme.colorScheme.onSurfaceVariant
                    )
                    Spacer(modifier = Modifier.height(2.dp))
                    Text(
                        text = if (device.valid) {
                            String.format(Locale.US, "X: %+.3f  Y: %+.3f  Z: %+.3f", device.posX, device.posY, device.posZ)
                        } else {
                            "Pose not valid"
                        },
                        style = MaterialTheme.typography.bodyMedium,
                        fontFamily = FontFamily.Monospace,
                        color = if (device.valid) MaterialTheme.colorScheme.onSurface else Color.Gray
                    )
                }
            }

            if (device.valid) {
                Spacer(modifier = Modifier.height(8.dp))
                Column {
                    Text(
                        text = "Orientation (quaternion)",
                        style = MaterialTheme.typography.labelMedium,
                        color = MaterialTheme.colorScheme.onSurfaceVariant
                    )
                    Spacer(modifier = Modifier.height(2.dp))
                    Text(
                        text = String.format(Locale.US, "w: %+.3f x: %+.3f y: %+.3f z: %+.3f", device.rotW, device.rotX, device.rotY, device.rotZ),
                        style = MaterialTheme.typography.bodySmall,
                        fontFamily = FontFamily.Monospace,
                        color = MaterialTheme.colorScheme.onSurfaceVariant
                    )
                }
            }

            if (device.hasInput) {
                Spacer(modifier = Modifier.height(12.dp))
                HorizontalDivider(color = MaterialTheme.colorScheme.surfaceVariant)
                Spacer(modifier = Modifier.height(12.dp))
                ControllerInputView(device)
            }
        }
    }
}

// Which inputs each kind of controller has (lh::ControllerType); trackers only report System (power button).
private fun buttonsFor(device: DeviceSnapshot): List<ControllerButton> = when {
    device.role != DeviceRole.CONTROLLER -> listOf(ControllerButton.SYSTEM)
    device.isViveWand -> listOf(
        ControllerButton.SYSTEM, ControllerButton.MENU, ControllerButton.TRIGGER, ControllerButton.GRIP,
        ControllerButton.TRACKPAD_TOUCH, ControllerButton.TRACKPAD
    )
    else -> ControllerButton.entries.filter { it != ControllerButton.MENU && it != ControllerButton.GRIP && it != ControllerButton.TRACKPAD }
}

private fun axesFor(device: DeviceSnapshot): List<ControllerAxis> = when {
    device.role != DeviceRole.CONTROLLER -> emptyList()
    device.isViveWand -> listOf(ControllerAxis.TRIGGER, ControllerAxis.TRACKPAD_X, ControllerAxis.TRACKPAD_Y)
    else -> ControllerAxis.entries.toList()
}

@OptIn(ExperimentalLayoutApi::class)
@Composable
private fun ControllerInputView(device: DeviceSnapshot) {
    Text(
        text = "Buttons",
        style = MaterialTheme.typography.labelMedium,
        color = MaterialTheme.colorScheme.onSurfaceVariant
    )
    Spacer(modifier = Modifier.height(6.dp))
    FlowRow(
        horizontalArrangement = Arrangement.spacedBy(6.dp),
        verticalArrangement = Arrangement.spacedBy(6.dp)
    ) {
        for (button in buttonsFor(device)) {
            val on = device.pressed(button)
            Box(
                modifier = Modifier
                    .background(
                        if (on) MaterialTheme.colorScheme.primary else MaterialTheme.colorScheme.surfaceVariant,
                        RoundedCornerShape(12.dp)
                    )
                    .padding(horizontal = 10.dp, vertical = 4.dp)
            ) {
                Text(
                    text = button.label,
                    style = MaterialTheme.typography.labelSmall,
                    color = if (on) MaterialTheme.colorScheme.onPrimary else MaterialTheme.colorScheme.onSurfaceVariant,
                    fontWeight = if (on) FontWeight.Bold else FontWeight.Normal
                )
            }
        }
    }

    val axes = axesFor(device)
    if (axes.isNotEmpty()) {
        Spacer(modifier = Modifier.height(10.dp))
        for (axis in axes) {
            val value = device.axis(axis)
            val signed = axis in setOf(
                ControllerAxis.THUMBSTICK_X, ControllerAxis.THUMBSTICK_Y, ControllerAxis.TRACKPAD_X, ControllerAxis.TRACKPAD_Y
            )
            Row(verticalAlignment = Alignment.CenterVertically, modifier = Modifier.padding(vertical = 2.dp)) {
                Text(
                    text = axis.label,
                    style = MaterialTheme.typography.labelSmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                    modifier = Modifier.width(80.dp)
                )
                LinearProgressIndicator(
                    progress = { if (signed) (value + 1f) / 2f else value.coerceIn(0f, 1f) },
                    modifier = Modifier.weight(1f).height(6.dp),
                    drawStopIndicator = {}
                )
                Text(
                    text = String.format(Locale.US, "%+.2f", value),
                    style = MaterialTheme.typography.labelSmall,
                    fontFamily = FontFamily.Monospace,
                    color = MaterialTheme.colorScheme.onSurface,
                    modifier = Modifier.width(52.dp).padding(start = 8.dp)
                )
            }
        }
    }
}
