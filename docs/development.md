# Development

[Back to the README](../README.md)

- [The library](#the-library)
- [Tools](#tools)
- [Building](#building)

## The library
All of the tracking is in a C++ library (`liblh`), separate from the SteamVR driver, so you can use it in your own app without SteamVR. `lh::Session` (`include/lh/session.hpp`) opens the devices, tracks them and gives you their poses, inputs and the base stations.

[The example project](../apps/example_app) can be used as a basic reference. The tools below are built on the same library, so you can look at them to see more of how it's used.

## Tools
- `lhcapture` records your devices' raw data. While it's recording, you can type a note and press enter to mark the time.
- `lhtool session FILE.lhraw` replays a recording through the whole tracking and prints what happened (`--trace OUT.jsonl` for every pose).
- `lhtool stats` shows per device data rates, `lhtool haptics SERIAL` tests a controller's vibration, `lhtool configs DIR` saves every connected device's config to `DIR`.
- `lhviz` is a 3D viewer that runs its own tracking without SteamVR.
- `openhouse-viewer` shows the running driver's status and log in a window.

## Building
```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build
```
Needs Eigen, Ceres, nlohmann-json and GTest. The viewers also need GLFW and OpenGL. On Linux, install the FreeType development package (`libfreetype-dev` on Debian and Ubuntu, `freetype-devel` on Fedora). The tests use short recordings from `tests/data/captures`.

The build makes the driver twice, the same library under two names:
- `build/openvr/lighthouse` goes in the place of SteamVR's own `drivers/lighthouse` files. This is what Monado and WiVRn load
- `build/openvr/openhouse` is a driver folder of its own, named `openhouse`, that SteamVR can be told about. Nothing in SteamVR's folder changes

To try a build in SteamVR with the second one, close SteamVR and turn SteamVR's own lighthouse driver off (the two can't share your dongles and devices, so openhouse does nothing while that one is on): add `"driver_lighthouse": { "enable": false }` to `steamvr.vrsettings`. Then register the folder:
```sh
vrpathreg adddriver /full/path/to/build/openvr/openhouse
```
In that order, because `vrpathreg adddriver` can open SteamVR by itself (on Windows it does when no headset is plugged in), and a SteamVR that is running writes its settings back from what it read when it started. `vrpathreg removedriver` with the same path and removing that setting undo it. `vrpathreg` is in SteamVR's `bin/win64` (`bin/vrpathreg.sh` on Linux).

A few things to know about it:
- On Windows, `vrpathreg` garbles a path with non-ASCII characters in it (a user folder like `C:\Users\Иван`) and SteamVR then can't find the driver. Keep the build folder's path plain. The installer writes those into `openvrpaths.vrpath` itself
- SteamVR loads the first driver named `openhouse` and skips the rest, so the installer takes a folder you registered by hand out of SteamVR's list when it installs
- On Linux, SteamVR runs in a container that may not see your system's Ceres. Use the packaged driver there (`scripts/build-linux.sh`)
- `VR_PATHREG_OVERRIDE` (the `openvrpaths.vrpath` to use) and `VR_CONFIG_PATH` (the folder `steamvr.vrsettings` is in) are SteamVR's own variables. What openhouse does for this kind of install follows them too (the installer's steps, the overlay's check when SteamVR starts and the driver's look at SteamVR's lighthouse switch), and the tests point them at temporary folders, so they never touch your SteamVR
- The real `vrpathreg adddriver` opens SteamVR even when those variables point it at a temporary list, and that SteamVR starts with the same variables. The tests use a stand-in for it (`tests/unit/fake_vrpathreg.cpp`)

For the release packages:
- `scripts/build-linux.sh` builds and packages the Linux one
- `scripts/build-windows.sh` cross builds and packages the Windows one with MinGW
- `scripts/build-firmware.sh` builds, tests and packages the lhbs firmware (needs `arm-none-eabi-gcc`)

The package scripts build their own Ceres through vcpkg, since the distro Ceres usually comes with SuiteSparse, which has GPL parts that can't be shipped with openhouse.
