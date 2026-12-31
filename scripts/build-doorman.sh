#!/usr/bin/env bash
# Builds the doorman firmware from scratch (dongle: nRF52840 Dongle; radio: Index-family nRF52 and
# Vive Tracker 1.0 nRF51) and runs the radio emulator test. The packages take the images through
# scripts/stage-firmwares.py.
set -euo pipefail
repo=$(cd "$(dirname "$0")/.." && pwd)
dm="$repo/doorman"
command -v arm-none-eabi-gcc >/dev/null || { echo 'Install the ARM toolchain (arm-none-eabi-gcc, with newlib) first' >&2; exit 1; }
# The dongle build also needs the host's own tools: a C compiler for tools/lzcheck, which checks each
# packed bank image, and python3 for the packer and the UF2 container. Without them make fails later
# with a bare "CreateProcess(NULL, cc ...) failed" that says nothing about what to install.
command -v cc >/dev/null || { echo 'Install a host C compiler (cc): the dongle build checks each packed bank image with tools/lzcheck' >&2; exit 1; }
command -v python3 >/dev/null || { echo 'Install python3: the build packs images with the scripts in doorman/tools' >&2; exit 1; }
make -s -C "$dm/dongle-fw" clean
make -s -C "$dm/radio-fw" clean
# Every image at once: each is one compiler run, its link (LTO) on one core.
jobs=$(python3 -c 'import os; print(os.cpu_count() or 4)')
make -s -j"$jobs" -C "$dm/dongle-fw"
make -s -j"$jobs" -C "$dm/radio-fw"
make -s -j"$jobs" -C "$dm/radio-fw" TARGET=idx
# The emulator drives each radio image's updater (SPI and over the air) before it can reach a device.
if command -v uv >/dev/null; then
  # --python 3: uv provides an interpreter even when there is no `python` on PATH (Windows, a
  # fresh container), which is what the bare `uv run python` needed.
  (cd "$dm/tools" && uv run -q --with unicorn --python 3 python radio_emu.py | tail -1 && uv run -q --with unicorn --python 3 python radio_emu.py --idx | tail -1)
else
  echo 'uv not found: skipping the radio emulator test (install uv to run it)' >&2
fi
