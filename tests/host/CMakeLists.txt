# cmake -S tests/host -B /tmp/fytmcud-cmake && cmake --build /tmp/fytmcud-cmake && ctest --test-dir /tmp/fytmcud-cmake --output-on-failure
cmake_minimum_required(VERSION 3.16)
project(fytmcud_host_tests CXX)

# FYTMCUD_SANITIZE: "address" (ASan + UBSan, default), "thread" (TSan) or "none".
set(FYTMCUD_SANITIZE "address" CACHE STRING "address | thread | none")
if(FYTMCUD_SANITIZE STREQUAL "address")
  add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all)
  add_link_options(-fsanitize=address,undefined)
elseif(FYTMCUD_SANITIZE STREQUAL "thread")
  add_compile_options(-fsanitize=thread -fno-omit-frame-pointer)
  add_link_options(-fsanitize=thread)
endif()

add_subdirectory(../.. fytmcud_core)

add_executable(fytmcud_host_tests
  main.cpp
  test_protocol.cpp
  test_encoder.cpp
  test_heartbeat.cpp
  test_power.cpp
  test_config.cpp
  test_threads.cpp
)
target_include_directories(fytmcud_host_tests PRIVATE .)
target_link_libraries(fytmcud_host_tests PRIVATE fytmcud_core)
target_compile_options(fytmcud_host_tests PRIVATE ${FYTMCUD_WARNINGS})

enable_testing()
add_test(NAME fytmcud_host_tests COMMAND fytmcud_host_tests)
