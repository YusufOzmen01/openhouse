# Development

[Back to the README](../README.md)

- [The library](#the-library)
- [Tools](#tools)
- [Building](#building)

## The library
All of the tracking is in a C++ library called `liblh`. It's separate from the SteamVR driver, so you can use it in your own app without SteamVR! `lh::Session` (`include/lh/session.hpp`) opens the devices, tracks them and gives you their poses, inputs and the base stations

You can use [the example project](../apps/example_app) as a basic reference. The tools below also use the same library, so you can look at them to see more of how it's used

## Tools
- `lhcapture` records the raw data of your devices. You can type a note and press enter while it's recording to mark that moment
- `lhtool session FILE.lhraw` replays a recording through the whole tracking and prints what happened (add `--trace OUT.jsonl` to get every pose)
- `lhtool stats` shows the data rate of each device, `lhtool haptics SERIAL` vibrates a controller and `lhtool configs DIR` saves the configs of all connected devices to `DIR`
- `lhviz` is a 3D viewer that does its own tracking without SteamVR
- `openhouse-viewer` shows the status and the log of the driver in a window

## Building
```sh
git clone --recurse-submodules https://github.com/YusufOzmen01/openhouse
cd openhouse
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build
```
If you've already cloned it without the submodules, run `git submodule update --init`

You need Eigen, Ceres, nlohmann-json and GTest. For the viewers, you also need GLFW and OpenGL. On Linux, install the FreeType development package too (`libfreetype-dev` on Debian and Ubuntu, `freetype-devel` on Fedora). The tests use the short recordings in `tests/data/captures`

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

For building the release packages
- `scripts/build-linux.sh` builds the Linux package
- `scripts/build-windows.sh` builds the Windows package with MinGW
- `scripts/build-firmware.sh` builds, tests and packages the lhbs firmware (needs `arm-none-eabi-gcc`)
- `scripts/build-doorman.sh` builds and tests the Doorman firmware for the dongles and radios (needs `arm-none-eabi-gcc`)
- `scripts/build-all.sh` builds the firmwares and both packages
- `scripts/bump-nix-release.sh` points the Nix flake at the new release (run it after publishing one)

The package scripts build their own Ceres with vcpkg. The one that comes with your distro usually has SuiteSparse in it, which has GPL parts that can't be shipped with openhouse
