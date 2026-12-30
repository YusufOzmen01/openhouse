package com.openhouse.demo.ui

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.gestures.detectTransformGestures
import androidx.compose.foundation.layout.*
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.drawscope.DrawScope
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.drawText
import androidx.compose.ui.text.rememberTextMeasurer
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.openhouse.model.SessionSnapshot
import kotlin.math.cos
import kotlin.math.sin
import kotlin.math.tan

private data class V3(val x: Float, val y: Float, val z: Float) {
    operator fun plus(o: V3) = V3(x + o.x, y + o.y, z + o.z)
    operator fun minus(o: V3) = V3(x - o.x, y - o.y, z - o.z)
    operator fun times(s: Float) = V3(x * s, y * s, z * s)
}

// v rotated by the unit quaternion (w, x, y, z).
private fun rotate(w: Float, qx: Float, qy: Float, qz: Float, v: V3): V3 {
    // t = 2 * cross(q.xyz, v); v' = v + w * t + cross(q.xyz, t)
    val tx = 2f * (qy * v.z - qz * v.y)
    val ty = 2f * (qz * v.x - qx * v.z)
    val tz = 2f * (qx * v.y - qy * v.x)
    return V3(
        v.x + w * tx + (qy * tz - qz * ty),
        v.y + w * ty + (qz * tx - qx * tz),
        v.z + w * tz + (qx * ty - qy * tx)
    )
}

/** An orbiting perspective camera around [target]; the session's world is Y up, in meters. */
private class Camera(val yaw: Float, val pitch: Float, val distance: Float, val target: V3, val size: Size) {
    private val cy = cos(yaw); private val sy = sin(yaw)
    private val cp = cos(pitch); private val sp = sin(pitch)
    private val focal = size.minDimension / (2f * tan(Math.toRadians(30.0).toFloat()))   // 60° field of view

    /** Screen position, or null when behind the camera. */
    fun project(p: V3): Offset? {
        val d = p - target
        // yaw about Y, then pitch about X, then back away by distance
        val x1 = cy * d.x - sy * d.z
        val z1 = sy * d.x + cy * d.z
        val y2 = cp * d.y - sp * z1
        val z2 = sp * d.y + cp * z1
        val depth = distance - z2
        if (depth < 0.05f) return null
        return Offset(size.width / 2f + focal * x1 / depth, size.height / 2f - focal * y2 / depth)
    }
}

private val kTrailLength = 90   // samples (~0.7 s at the UI's poll rate)

@Composable
fun PoseVisualizer(snapshot: SessionSnapshot?, modifier: Modifier = Modifier) {
    var yaw by remember { mutableFloatStateOf(0.6f) }
    var pitch by remember { mutableFloatStateOf(0.45f) }
    var distance by remember { mutableFloatStateOf(4f) }
    val trails = remember { mutableStateMapOf<String, List<V3>>() }
    val textMeasurer = rememberTextMeasurer()

    // Recent positions per tracking device.
    LaunchedEffect(snapshot) {
        snapshot?.devices?.forEach { d ->
            if (d.valid) {
                val trail = (trails[d.serial] ?: emptyList()) + V3(d.posX, d.posY, d.posZ)
                trails[d.serial] = if (trail.size > kTrailLength) trail.takeLast(kTrailLength) else trail
            } else {
                trails.remove(d.serial)
            }
        }
    }

    Card(
        modifier = modifier.fillMaxWidth(),
        colors = CardDefaults.cardColors(containerColor = MaterialTheme.colorScheme.surface)
    ) {
        Column(modifier = Modifier.padding(16.dp)) {
            Text("Live View", style = MaterialTheme.typography.titleMedium)
            Text(
                "Drag to orbit, pinch to zoom, double-tap to reset",
                style = MaterialTheme.typography.labelSmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant
            )
            Spacer(Modifier.height(8.dp))
            Canvas(
                modifier = Modifier
                    .fillMaxWidth()
                    .height(320.dp)
                    .background(Color(0xFF0D1117), MaterialTheme.shapes.small)
                    .pointerInput(Unit) {
                        detectTransformGestures { _, pan, zoom, _ ->
                            yaw += pan.x * 0.008f
                            pitch = (pitch + pan.y * 0.008f).coerceIn(-1.4f, 1.4f)
                            distance = (distance / zoom).coerceIn(0.5f, 30f)
                        }
                    }
                    .pointerInput(Unit) {
                        detectTapGestures(onDoubleTap = { yaw = 0.6f; pitch = 0.45f; distance = 4f })
                    }
            ) {
                val devices = snapshot?.devices?.filter { it.valid } ?: emptyList()
                val bases = snapshot?.bases?.filter { it.known } ?: emptyList()
                // Look at the middle of the tracked devices (or of the base stations, or the origin).
                val points = devices.map { V3(it.posX, it.posY, it.posZ) }
                    .ifEmpty { bases.map { V3(it.posX, it.posY, it.posZ) } }
                val target = if (points.isEmpty()) V3(0f, 0f, 0f)
                else points.reduce { a, b -> a + b } * (1f / points.size)
                val cam = Camera(yaw, pitch, distance, target, size)

                drawGrid(cam, target)

                for (b in bases) {
                    val p = V3(b.posX, b.posY, b.posZ)
                    val color = if (b.learned) Color(0xFF7EE787) else Color(0xFFE3B341)
                    val at = cam.project(p) ?: continue
                    drawRect(color, topLeft = at - Offset(9f, 9f), size = Size(18f, 18f))
                    // A base station faces along its -Z.
                    cam.project(p + rotate(b.rotW, b.rotX, b.rotY, b.rotZ, V3(0f, 0f, -0.4f)))?.let {
                        drawLine(color.copy(alpha = 0.7f), at, it, strokeWidth = 3f)
                    }
                    drawText(textMeasurer, "${b.serial.takeLast(4)} ${b.channel}", at + Offset(12f, -10f),
                        TextStyle(color = color, fontSize = 10.sp))
                }

                for (trail in trails.values) {
                    val pts = trail.mapNotNull { cam.project(it) }
                    for (i in 1 until pts.size) {
                        drawLine(Color(0xFF58A6FF).copy(alpha = i.toFloat() / pts.size * 0.6f), pts[i - 1], pts[i], strokeWidth = 2f)
                    }
                }

                for (d in devices) {
                    val p = V3(d.posX, d.posY, d.posZ)
                    val at = cam.project(p) ?: continue
                    val axes = listOf(
                        V3(0.12f, 0f, 0f) to Color(0xFFFF6B6B),
                        V3(0f, 0.12f, 0f) to Color(0xFF7EE787),
                        V3(0f, 0f, 0.12f) to Color(0xFF58A6FF)
                    )
                    for ((axis, color) in axes) {
                        cam.project(p + rotate(d.rotW, d.rotX, d.rotY, d.rotZ, axis))?.let {
                            drawLine(color, at, it, strokeWidth = 5f)
                        }
                    }
                    drawCircle(Color.White, radius = 6f, center = at)
                    drawText(textMeasurer, "${d.role.label} ${d.serial.takeLast(4)}", at + Offset(10f, 6f),
                        TextStyle(color = Color.White, fontSize = 10.sp))
                }

                if (devices.isEmpty() && bases.isEmpty()) {
                    drawText(textMeasurer, "No poses yet", Offset(24f, 24f),
                        TextStyle(color = Color.Gray, fontSize = 13.sp))
                }
            }
        }
    }
}

// A 4 x 4 m floor grid (y = 0) around the target, 0.5 m apart, with the world axes at the origin.
private fun DrawScope.drawGrid(cam: Camera, target: V3) {
    val cx = Math.round(target.x * 2f) / 2f
    val cz = Math.round(target.z * 2f) / 2f
    val line = Color(0xFF30363D)
    for (i in -4..4) {
        val o = i * 0.5f
        val a = cam.project(V3(cx + o, 0f, cz - 2f)); val b = cam.project(V3(cx + o, 0f, cz + 2f))
        if (a != null && b != null) drawLine(line, a, b, strokeWidth = 1.5f)
        val c = cam.project(V3(cx - 2f, 0f, cz + o)); val d = cam.project(V3(cx + 2f, 0f, cz + o))
        if (c != null && d != null) drawLine(line, c, d, strokeWidth = 1.5f)
    }
    val origin = cam.project(V3(0f, 0f, 0f)) ?: return
    listOf(V3(0.3f, 0f, 0f) to Color(0xFFFF6B6B), V3(0f, 0.3f, 0f) to Color(0xFF7EE787), V3(0f, 0f, 0.3f) to Color(0xFF58A6FF))
        .forEach { (v, color) -> cam.project(v)?.let { drawLine(color.copy(alpha = 0.5f), origin, it, strokeWidth = 2f) } }
}
