#!/usr/bin/env bash
# Run the packet and finger solver tests without SteamVR.
set -euo pipefail
repo=$(cd "$(dirname "$0")/.." && pwd)
cd "$repo"
out="${1:-build-index-splay-estimation-test}"
mkdir -p "$out"
"${CXX:-g++}" -std=c++20 -Wall -Wextra -Wpedantic -Wno-unused-parameter -O2 -Iinclude -Isrc \
  tests/standalone/index_splay_estimation_test.cpp src/runtime/index_input.cpp \
  src/transport/usb/report_parser.cpp src/transport/usb/wireless_decoder.cpp \
  src/runtime/log_level.cpp -o "$out/index_splay_estimation_test"
"$out/index_splay_estimation_test"
python3 tests/standalone/test_index_splay_estimation_capture.py
