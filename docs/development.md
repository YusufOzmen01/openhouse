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

For building the release packages
- `scripts/build-linux.sh` builds the Linux package
- `scripts/build-windows.sh` builds the Windows package with MinGW
- `scripts/build-firmware.sh` builds, tests and packages the lhbs firmware (needs `arm-none-eabi-gcc`)
- `scripts/build-doorman.sh` builds and tests the Doorman firmware for the dongles and radios (needs `arm-none-eabi-gcc`)
- `scripts/build-all.sh` builds the firmwares and both packages
- `scripts/bump-nix-release.sh` points the Nix flake at the new release (run it after publishing one)

The package scripts build their own Ceres with vcpkg. The one that comes with your distro usually has SuiteSparse in it, which has GPL parts that can't be shipped with openhouse
