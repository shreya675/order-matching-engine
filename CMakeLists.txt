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
option(OME_SANITIZE "Enable AddressSanitizer + UBSan (GCC/Clang only)" OFF)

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
)
target_include_directories(ome PUBLIC include)
ome_enable_warnings(ome)

if(OME_SANITIZE AND NOT MSVC)
  target_compile_options(ome PUBLIC -fsanitize=address,undefined -fno-omit-frame-pointer)
  target_link_options(ome PUBLIC -fsanitize=address,undefined)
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
    tests/replay_test.cpp
    tests/differential_test.cpp
  )
  target_link_libraries(ome_tests PRIVATE ome GTest::gtest_main)
  # Tells the replay test where to find its scenario files.
  target_compile_definitions(ome_tests PRIVATE
    OME_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/data"
  )

  include(GoogleTest)
  gtest_discover_tests(ome_tests)
endif()
