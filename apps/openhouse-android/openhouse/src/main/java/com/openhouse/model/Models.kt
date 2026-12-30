package com.openhouse.model

enum class DeviceRole(val label: String) {
    HMD("HMD"),
    CONTROLLER("Controller"),
    TRACKER("Tracker"),
    BASE_STATION("BaseStation");

    companion object {
        fun fromString(str: String): DeviceRole = when (str.lowercase()) {
            "hmd" -> HMD
            "controller" -> CONTROLLER
            "basestation", "base_station" -> BASE_STATION
            else -> TRACKER
        }
    }
}

enum class TrackingState(val label: String) {
    DISCONNECTED("Disconnected"),
    UNINITIALIZED("Uninitialized"),
    ACQUIRING("Acquiring"),
    TRACKING("Tracking"),
    COASTING("Coasting"),
    LOST("Lost");

    companion object {
        fun fromString(str: String): TrackingState = when (str.lowercase()) {
            "tracking" -> TRACKING
            "coasting" -> COASTING
            "lost" -> LOST
            "acquiring" -> ACQUIRING
            "uninitialized" -> UNINITIALIZED
            else -> DISCONNECTED
        }
    }
}

data class Pose3D(
    val x: Float = 0f,
    val y: Float = 0f,
    val z: Float = 0f
)

data class Quaternion(
    val w: Float = 1f,
    val x: Float = 0f,
    val y: Float = 0f,
    val z: Float = 0f
)

/** lh::ControllerInput's buttons, in the bit order the JNI packs them. */
enum class ControllerButton(val label: String) {
    SYSTEM("System"), A("A"), B("B"), TRIGGER("Trigger"), THUMBSTICK("Stick click"),
    TRACKPAD_TOUCH("Pad touch"), TRACKPAD("Pad click"), GRIP("Grip"), MENU("Menu"), SYSTEM_TOUCH("System touch"),
    A_TOUCH("A touch"), B_TOUCH("B touch"), TRIGGER_TOUCH("Trigger touch"), THUMBSTICK_TOUCH("Stick touch")
}

/** lh::ControllerInput's analog values, in the order the JNI packs them. */
enum class ControllerAxis(val label: String) {
    TRIGGER("Trigger"), THUMBSTICK_X("Stick X"), THUMBSTICK_Y("Stick Y"), TRACKPAD_X("Pad X"), TRACKPAD_Y("Pad Y"),
    TRACKPAD_FORCE("Pad force"), GRIP_FORCE("Grip force"), FINGER_INDEX("Index"), FINGER_MIDDLE("Middle"),
    FINGER_RING("Ring"), FINGER_PINKY("Pinky")
}

data class DeviceSnapshot(
    val serial: String,
    val roleStr: String,
    val stateStr: String,
    val valid: Boolean,
    val posX: Float,
    val posY: Float,
    val posZ: Float,
    val rotW: Float,
    val rotX: Float,
    val rotY: Float,
    val rotZ: Float,
    val velX: Float,
    val velY: Float,
    val velZ: Float,
    val hasInput: Boolean = false,
    val buttons: Int = 0,             // ControllerButton bits
    val controllerTypeId: Int = 0,    // lh::ControllerType: 0 Index, 1 Vive wand, 2 mapped
    val axes: FloatArray = FloatArray(ControllerAxis.entries.size),  // ControllerAxis order
    val batteryPercent: Int = -1      // -1 unknown
) {
    fun pressed(button: ControllerButton): Boolean = buttons and (1 shl button.ordinal) != 0
    fun axis(axis: ControllerAxis): Float = axes.getOrElse(axis.ordinal) { 0f }
    val isViveWand: Boolean get() = controllerTypeId == 1

    val role: DeviceRole get() = DeviceRole.fromString(roleStr)
    val state: TrackingState get() = TrackingState.fromString(stateStr)
    val position: Pose3D get() = Pose3D(posX, posY, posZ)
    val rotation: Quaternion get() = Quaternion(rotW, rotX, rotY, rotZ)
    val velocity: Pose3D get() = Pose3D(velX, velY, velZ)
}

data class BaseStationSnapshot(
    val serial: String,
    val channel: String,
    val learned: Boolean,
    val known: Boolean,
    val posX: Float,
    val posY: Float,
    val posZ: Float,
    val rotW: Float = 1f,
    val rotX: Float = 0f,
    val rotY: Float = 0f,
    val rotZ: Float = 0f
) {
    val position: Pose3D get() = Pose3D(posX, posY, posZ)
    val rotation: Quaternion get() = Quaternion(rotW, rotX, rotY, rotZ)
}

data class SessionSnapshot(
    val roomId: String,
    val devices: Array<DeviceSnapshot>,
    val bases: Array<BaseStationSnapshot>
) {
    override fun equals(other: Any?): Boolean {
        if (this === other) return true
        if (javaClass != other?.javaClass) return false
        other as SessionSnapshot
        if (roomId != other.roomId) return false
        if (!devices.contentEquals(other.devices)) return false
        if (!bases.contentEquals(other.bases)) return false
        return true
    }

    override fun hashCode(): Int {
        var result = roomId.hashCode()
        result = 31 * result + devices.contentHashCode()
        result = 31 * result + bases.contentHashCode()
        return result
    }
}

data class SessionEvent(
    val typeId: Int,
    val text: String,
    val serial: String
) {
    val typeName: String get() = when (typeId) {
        0 -> "Log"
        1 -> "DeviceConnected"
        2 -> "DeviceDisconnected"
        3 -> "DeviceActivated"
        4 -> "TrackingStateChanged"
        5 -> "BaseStationSeen"
        6 -> "BaseStationLocated"
        7 -> "RoomChanged"
        8 -> "SettingsChanged"
        else -> "Event($typeId)"
    }
}

