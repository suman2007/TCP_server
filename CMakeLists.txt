cmake_minimum_required(VERSION 3.20)
project(tcp_server LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(TCPSERVER_BUILD_TESTS "Build the GoogleTest unit tests" ON)

find_package(Threads REQUIRED)

# --- library -----------------------------------------------------------------
add_library(tcpserver
  src/logger.cpp
  src/socket.cpp
  src/thread_pool.cpp
  src/tcp_server.cpp)
target_include_directories(tcpserver PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(tcpserver PUBLIC Threads::Threads)
if(WIN32)
  target_link_libraries(tcpserver PUBLIC ws2_32)
endif()

if(MSVC)
  target_compile_options(tcpserver PRIVATE /W4 /permissive-)
else()
  target_compile_options(tcpserver PRIVATE -Wall -Wextra -Wpedantic -Wshadow -Wconversion)
endif()

# --- executables -------------------------------------------------------------
add_executable(echo_server apps/echo_server.cpp)
target_link_libraries(echo_server PRIVATE tcpserver)

add_executable(bench_client bench/bench_client.cpp)
target_link_libraries(bench_client PRIVATE tcpserver)

# --- tests -------------------------------------------------------------------
if(TCPSERVER_BUILD_TESTS)
  enable_testing()

  # Prefer an installed GoogleTest; otherwise download a pinned release.
  find_package(GTest CONFIG QUIET)
  if(NOT GTest_FOUND)
    include(FetchContent)
    FetchContent_Declare(googletest
      URL https://github.com/google/googletest/archive/refs/tags/v1.15.2.tar.gz
      DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
    set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
    set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(googletest)
  endif()

  add_executable(unit_tests
    tests/logger_test.cpp
    tests/thread_pool_test.cpp
    tests/tcp_server_test.cpp)
  target_link_libraries(unit_tests PRIVATE tcpserver GTest::gtest_main)

  include(GoogleTest)
  gtest_discover_tests(unit_tests DISCOVERY_TIMEOUT 30)
endif()
