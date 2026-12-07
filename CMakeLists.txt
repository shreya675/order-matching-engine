cmake_minimum_required(VERSION 3.16)
project(order_matching_engine VERSION 0.2.0 LANGUAGES CXX)

# ---- Language standard -------------------------------------------------
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Default to an optimised build when the user does not pick one.
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(OME_BUILD_TESTS "Build the unit tests (downloads GoogleTest)" ON)
option(OME_BUILD_BENCH "Build the benchmark program" ON)
option(OME_SANITIZE "Enable AddressSanitizer + UBSan (GCC/Clang only)" OFF)
option(OME_TSAN "Enable ThreadSanitizer, which detects data races (GCC/Clang only)" OFF)

if(OME_SANITIZE AND OME_TSAN)
  message(FATAL_ERROR "OME_SANITIZE and OME_TSAN cannot be combined; use separate build folders.")
endif()

# The pipeline runs the order book on its own thread.
find_package(Threads REQUIRED)

# Strict warnings for our own code.
function(ome_enable_warnings target)
  if(MSVC)
    target_compile_options(${target} PRIVATE /W4 /permissive-)
  else()
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Wconversion)
  endif()
endfunction()

# ---- Core library ------------------------------------------------------
add_library(ome
  src/order_book.cpp
  src/replay.cpp
  src/wire.cpp
)
target_include_directories(ome PUBLIC include)
target_link_libraries(ome PUBLIC Threads::Threads)
ome_enable_warnings(ome)

if(OME_SANITIZE AND NOT MSVC)
  target_compile_options(ome PUBLIC -fsanitize=address,undefined -fno-omit-frame-pointer)
  target_link_options(ome PUBLIC -fsanitize=address,undefined)
endif()

if(OME_TSAN AND NOT MSVC)
  target_compile_options(ome PUBLIC -fsanitize=thread -fno-omit-frame-pointer)
  target_link_options(ome PUBLIC -fsanitize=thread)
endif()

# ---- Programs ----------------------------------------------------------
# ome_demo: a short walkthrough printed to the screen.
add_executable(ome_demo src/main.cpp)
target_link_libraries(ome_demo PRIVATE ome)
ome_enable_warnings(ome_demo)

# ome_replay: runs a file of order commands and prints every event.
add_executable(ome_replay src/replay_main.cpp)
target_link_libraries(ome_replay PRIVATE ome)
ome_enable_warnings(ome_replay)

# ---- Network layer -----------------------------------------------------
# The TCP gateway uses epoll, which only exists on Linux (including WSL).
# Everything else in the project builds without it.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  set(OME_HAS_NETWORK ON)

  add_library(ome_net
    src/gateway.cpp
    src/tcp_client.cpp
  )
  target_link_libraries(ome_net PUBLIC ome)
  ome_enable_warnings(ome_net)

  # ome_gateway: the matching engine as a TCP server.
  add_executable(ome_gateway src/gateway_main.cpp)
  target_link_libraries(ome_gateway PRIVATE ome_net)
  ome_enable_warnings(ome_gateway)

  # ome_send: a small client that sends a file of commands to ome_gateway.
  add_executable(ome_send src/send_main.cpp)
  target_link_libraries(ome_send PRIVATE ome_net)
  ome_enable_warnings(ome_send)
else()
  set(OME_HAS_NETWORK OFF)
endif()

# ---- Benchmark ---------------------------------------------------------
# ome_workload generates realistic order streams. It is a separate library so
# the tests can check the generator as well.
add_library(ome_workload bench/workload.cpp)
target_include_directories(ome_workload PUBLIC bench)
target_link_libraries(ome_workload PUBLIC ome)
ome_enable_warnings(ome_workload)

if(OME_BUILD_BENCH)
  # ome_bench: measures throughput and per-command latency.
  add_executable(ome_bench bench/benchmark.cpp)
  target_link_libraries(ome_bench PRIVATE ome_workload)
  ome_enable_warnings(ome_bench)

  # ome_pipeline_bench: measures the three-thread pipeline, comparing the
  # lock-free queue with the mutex queue.
  add_executable(ome_pipeline_bench bench/pipeline_benchmark.cpp)
  target_link_libraries(ome_pipeline_bench PRIVATE ome_workload)
  ome_enable_warnings(ome_pipeline_bench)

  # ome_netbench: measures the engine through a real TCP connection.
  if(OME_HAS_NETWORK)
    add_executable(ome_netbench bench/net_benchmark.cpp)
    target_link_libraries(ome_netbench PRIVATE ome_workload ome_net)
    ome_enable_warnings(ome_netbench)
  endif()
endif()

# ---- Unit tests --------------------------------------------------------
if(OME_BUILD_TESTS)
  include(FetchContent)
  FetchContent_Declare(
    googletest
    URL https://github.com/google/googletest/archive/refs/tags/v1.14.0.zip
  )
  # Keep GoogleTest on the same C runtime as the project on Windows.
  set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
  FetchContent_MakeAvailable(googletest)

  enable_testing()
  add_executable(ome_tests
    tests/order_book_test.cpp
    tests/order_pool_test.cpp
    tests/order_index_test.cpp
    tests/price_ladder_test.cpp
    tests/queue_test.cpp
    tests/engine_test.cpp
    tests/wire_test.cpp
    tests/replay_test.cpp
    tests/differential_test.cpp
    tests/workload_test.cpp
  )
  target_link_libraries(ome_tests PRIVATE ome ome_workload GTest::gtest_main)
  if(OME_HAS_NETWORK)
    target_sources(ome_tests PRIVATE tests/gateway_test.cpp)
    target_link_libraries(ome_tests PRIVATE ome_net)
  endif()
  # Tells the replay test where to find its scenario files.
  target_compile_definitions(ome_tests PRIVATE
    OME_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/data"
  )

  include(GoogleTest)
  gtest_discover_tests(ome_tests)

  # A tiny benchmark run, so a change that breaks ome_bench is caught by the
  # tests. Its timings mean nothing at this size; it only has to finish.
  if(OME_BUILD_BENCH)
    add_test(NAME Benchmark.SmokeRun
             COMMAND ome_bench --commands 20000 --depth 500 --runs 1)
    add_test(NAME PipelineBenchmark.SmokeRun
             COMMAND ome_pipeline_bench --commands 20000 --depth 500 --runs 1 --rate 200000)
    if(OME_HAS_NETWORK)
      add_test(NAME NetworkBenchmark.SmokeRun
               COMMAND ome_netbench --commands 20000 --depth 500 --runs 1
                       --rate 20000 --seconds 1)
    endif()
  endif()
endif()
