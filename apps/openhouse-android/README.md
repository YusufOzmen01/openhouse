# openhouse for Android

The openhouse library on Android, plus a small demo app.

- **`:openhouse`**: an Android library (AAR). It contains `liblh` built with the NDK, a JNI bridge (`src/main/cpp/lighthouse_jni.cpp`) and a Kotlin API (`LighthouseManager`, `LighthouseSession`, `UsbDongleManager`).
- **`:app`**: a Jetpack Compose demo. It tracks live from a USB device or dongle (over USB OTG), or replays a recording (`.lhraw`), and shows the devices, base stations and session events.

## How USB works
Android apps can't open `/dev/hidraw*`. Instead:
1. `UsbDongleManager` finds Valve (`0x28de`) and Doorman (`0x6767`) devices and asks for USB permission.
2. It opens them with `UsbManager.openDevice()` and registers each HID interface's file descriptor and endpoints with `LighthouseSession.registerUsbDevice()`.
3. The hidapi backend in `third_party/hidapi/android` claims the interface and serves openhouse's `hid_*` calls through usbdevfs ioctls on that descriptor.

Nothing else in openhouse changes. It enumerates and opens these devices as it would on a PC. Settings and the room map are kept in the app's files directory.

## Building
You need the Android SDK, NDK 27.2.12479018 and CMake 3.22.1 (all installable from Android Studio's SDK Manager), plus JDK 17 or newer.

```sh
cd apps/openhouse-android
./gradlew :app:assembleDebug
adb install app/build/outputs/apk/debug/app-debug.apk
```

The first build downloads and builds Eigen, nlohmann-json and Ceres (with miniglog, without SuiteSparse or LAPACK) through CMake's FetchContent. The library is built for `arm64-v8a` and `x86_64`.

You can also open `apps/openhouse-android` in Android Studio.

## Using the library in your app
```kotlin
val manager = LighthouseManager(context)
manager.usbDongleManager.scanDevices()        // asks for USB permission, registers the devices
manager.startUsbSession()                     // or startReplaySession("/path/to/input.lhraw")

lifecycleScope.launch {
    manager.snapshot.collect { snap ->
        snap?.devices?.forEach { d -> Log.d("lh", "${d.serial} ${d.stateStr} ${d.posX} ${d.posY} ${d.posZ}") }
    }
}

manager.close()
```
