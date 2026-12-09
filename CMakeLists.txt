# Host build of the portable fytmcud core (no Android, no binder). The Android build will use
# Android.bp instead; see README.md.
cmake_minimum_required(VERSION 3.16)
project(fytmcud_core CXX)

add_library(fytmcud_core STATIC
  src/Fyt6315Protocol.cpp
  src/Encoder.cpp
  src/Heartbeat.cpp
  src/PowerMachine.cpp
  src/Config.cpp
  src/SettingsQueue.cpp
)
find_package(Threads REQUIRED)
target_link_libraries(fytmcud_core PUBLIC Threads::Threads)
target_include_directories(fytmcud_core PUBLIC src)
target_compile_features(fytmcud_core PUBLIC cxx_std_17)
# One warning set for the core and its tests (also used by tests/host/run_tests.sh).
set(FYTMCUD_WARNINGS -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wno-sign-conversion -Werror
    CACHE INTERNAL "fytmcud warning flags")
target_compile_options(fytmcud_core PRIVATE ${FYTMCUD_WARNINGS})
