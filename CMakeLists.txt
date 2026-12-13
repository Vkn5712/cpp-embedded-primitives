cmake_minimum_required(VERSION 3.25)
project(embedded_primitives VERSION 1.0.0 LANGUAGES C CXX)

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(EP_BUILD_TESTS "Build the unit tests" ON)
option(EP_WERROR "Treat warnings as errors" ON)
set(EP_SANITIZE "" CACHE STRING "Sanitizers: address,undefined or thread (GCC/Clang)")

find_package(Threads REQUIRED)

# Warnings for everything built here (not for GoogleTest).
add_library(ep_warnings INTERFACE)
if(MSVC)
  # C4324 "structure was padded due to alignment specifier": that padding is the point of the
  # alignas(64) members, which keep the ring's indices on separate cache lines.
  target_compile_options(ep_warnings INTERFACE /W4 /permissive- /wd4324 $<$<BOOL:${EP_WERROR}>:/WX>)
else()
  target_compile_options(ep_warnings INTERFACE -Wall -Wextra -Wpedantic -Wshadow -Wconversion
                         -Wsign-conversion -Wnull-dereference -Wdouble-promotion
                         $<$<BOOL:${EP_WERROR}>:-Werror>)
endif()

if(EP_SANITIZE)
  add_compile_options(-fsanitize=${EP_SANITIZE} -fno-omit-frame-pointer -fno-sanitize-recover=all)
  add_link_options(-fsanitize=${EP_SANITIZE})
endif()

# The C pool is a real library; the C++ parts are header-only.
add_library(ep src/pool.c)
target_include_directories(ep PUBLIC include)
target_link_libraries(ep PUBLIC Threads::Threads PRIVATE ep_warnings)

add_executable(sensor_pipeline apps/sensor_pipeline.cpp)
target_link_libraries(sensor_pipeline PRIVATE ep ep_warnings)

add_executable(ring_bench bench/ring_bench.cpp)
target_link_libraries(ring_bench PRIVATE ep ep_warnings)

if(EP_BUILD_TESTS)
  enable_testing()
  include(FetchContent)
  FetchContent_Declare(googletest
    URL https://github.com/google/googletest/archive/refs/tags/v1.18.0.tar.gz
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SYSTEM)   # strict warnings are for this project's code, not GoogleTest's headers
  set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
  set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
  FetchContent_MakeAvailable(googletest)
  include(GoogleTest)

  add_executable(ep_tests tests/test_pool.cpp tests/test_spsc_ring.cpp tests/test_lockfree_pool.cpp
                          tests/test_thread_pool.cpp)
  target_link_libraries(ep_tests PRIVATE ep ep_warnings GTest::gtest_main)
  # PRE_TEST: list the tests when ctest runs, not at build time, so cross-compiled binaries
  # are only run under the emulator (CMAKE_CROSSCOMPILING_EMULATOR).
  gtest_discover_tests(ep_tests DISCOVERY_MODE PRE_TEST DISCOVERY_TIMEOUT 120)

  # The pool header used from plain C, compiled as C99.
  add_executable(pool_c_check tests/pool_c_check.c)
  target_link_libraries(pool_c_check PRIVATE ep ep_warnings)
  add_test(NAME pool_c_check COMMAND pool_c_check)

  add_test(NAME sensor_pipeline_smoke COMMAND sensor_pipeline --rate 20000 --seconds 1 --check)
endif()
