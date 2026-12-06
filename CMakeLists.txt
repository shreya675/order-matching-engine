cmake_minimum_required(VERSION 3.16)
project(order_matching_engine VERSION 0.1.0 LANGUAGES CXX)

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

# ---- Core library ------------------------------------------------------
add_library(ome src/order_book.cpp)
target_include_directories(ome PUBLIC include)

if(MSVC)
  target_compile_options(ome PRIVATE /W4 /permissive-)
else()
  target_compile_options(ome PRIVATE -Wall -Wextra -Wpedantic -Wconversion)
endif()

if(OME_SANITIZE AND NOT MSVC)
  target_compile_options(ome PUBLIC -fsanitize=address,undefined -fno-omit-frame-pointer)
  target_link_options(ome PUBLIC -fsanitize=address,undefined)
endif()

# ---- Demo program ------------------------------------------------------
add_executable(ome_demo src/main.cpp)
target_link_libraries(ome_demo PRIVATE ome)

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
  add_executable(ome_tests tests/order_book_test.cpp)
  target_link_libraries(ome_tests PRIVATE ome GTest::gtest_main)

  include(GoogleTest)
  gtest_discover_tests(ome_tests)
endif()
