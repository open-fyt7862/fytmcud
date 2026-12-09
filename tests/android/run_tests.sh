#!/usr/bin/env bash
# Host tests for the fytmcud Android wrapper (android/).
#   ./run_tests.sh                   C++ wrapper tests (ASan + UBSan) and the static validator
#   ./run_tests.sh daemon            only C++ tests whose name contains "daemon"
#   SANITIZE=thread ./run_tests.sh   TSan (the daemon_* and service_* tests run real threads)
#   CXX=g++ SANITIZE=none ./run_tests.sh
# Compiles the portable wrapper (android/src/*.cpp, not android/src/android/*) against the core
# sources with the core's warning set. The Android-only files need the NDK/AOSP headers and are
# covered by the static validator instead.
set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
core="$here/../../src"
wrap="$here/../../android"
mode="${SANITIZE:-address}"
out="${FYTMCUD_TEST_OUT:-${TMPDIR:-/tmp}/fytmcud-android-host-tests-$mode}"
cxx="${CXX:-c++}"
flags=(-std=c++17 -O1 -g -pthread -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wno-sign-conversion -Werror)
case "$mode" in
  address|1) flags+=(-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all) ;;
  thread) flags+=(-fsanitize=thread -fno-omit-frame-pointer) ;;
  none|0) ;;
  *) echo "SANITIZE must be address, thread or none" >&2; exit 2 ;;
esac
libs=()
[ "$(uname -s)" = Linux ] && libs+=(-lutil)

mkdir -p "$out"
"$cxx" "${flags[@]}" -I"$core" -I"$wrap/src" -I"$here" \
  "$core"/Fyt6315Protocol.cpp "$core"/Encoder.cpp "$core"/Heartbeat.cpp "$core"/PowerMachine.cpp \
  "$core"/Config.cpp "$core"/SettingsQueue.cpp \
  "$wrap"/src/Adapters.cpp "$wrap"/src/CallerAuth.cpp "$wrap"/src/ClientRegistry.cpp "$wrap"/src/ControlLoop.cpp \
  "$wrap"/src/Daemon.cpp "$wrap"/src/EventLog.cpp "$wrap"/src/LinkManager.cpp "$wrap"/src/SerialPort.cpp "$wrap"/src/ServiceCore.cpp \
  "$wrap"/src/SuspendWakeLock.cpp "$wrap"/src/WakeFd.cpp \
  "$here"/main.cpp "$here"/test_auth.cpp "$here"/test_registry.cpp "$here"/test_wakelock.cpp "$here"/test_link.cpp \
  "$here"/test_control.cpp "$here"/test_service.cpp "$here"/test_daemon.cpp "$here"/test_serial.cpp "$here"/test_eventlog.cpp \
  ${libs[@]+"${libs[@]}"} -o "$out/fytmcud_android_host_tests"
FYTMCUD_ANDROID_DIR="$wrap" "$out/fytmcud_android_host_tests" "$@"

if [ "$#" -eq 0 ]; then
  PYTHONDONTWRITEBYTECODE=1 python3 -m unittest -q "$here/check_android_wrapper.py" 2>&1 \
    || { echo "static validator failed" >&2; exit 1; }
  PYTHONDONTWRITEBYTECODE=1 python3 "$here/check_android_wrapper.py" --summary
fi
