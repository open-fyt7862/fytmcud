#!/usr/bin/env bash
# Builds and runs the fytmcud host tests with the system C++ compiler (no CMake needed).
#   ./run_tests.sh                   all tests, ASan + UBSan
#   ./run_tests.sh power             only tests whose name contains "power"
#   SANITIZE=thread ./run_tests.sh   TSan (the threaded tests are the interesting ones)
#   CXX=g++ SANITIZE=none ./run_tests.sh
# The warning flags match FYTMCUD_WARNINGS in CMakeLists.txt.
set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
src="$here/../../src"
mode="${SANITIZE:-address}"
out="${FYTMCUD_TEST_OUT:-${TMPDIR:-/tmp}/fytmcud-host-tests-$mode}"
cxx="${CXX:-c++}"
flags=(-std=c++17 -O1 -g -pthread -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wno-sign-conversion -Werror)
case "$mode" in
  address|1) flags+=(-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all) ;;
  thread) flags+=(-fsanitize=thread -fno-omit-frame-pointer) ;;
  none|0) ;;
  *) echo "SANITIZE must be address, thread or none" >&2; exit 2 ;;
esac

mkdir -p "$out"
"$cxx" "${flags[@]}" -I"$src" -I"$here" \
  "$src"/Fyt6315Protocol.cpp "$src"/Encoder.cpp "$src"/Heartbeat.cpp "$src"/PowerMachine.cpp "$src"/Config.cpp \
  "$src"/SettingsQueue.cpp \
  "$here"/main.cpp "$here"/test_protocol.cpp "$here"/test_encoder.cpp "$here"/test_heartbeat.cpp \
  "$here"/test_power.cpp "$here"/test_config.cpp "$here"/test_threads.cpp \
  -o "$out/fytmcud_host_tests"
"$out/fytmcud_host_tests" "$@"
