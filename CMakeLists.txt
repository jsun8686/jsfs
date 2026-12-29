cmake_minimum_required(VERSION 3.20)

project(jsfs LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Debug)
endif()

option(JSFS_WITH_MF "Enable NPU device wheel in mf adapter (requires CANN)" OFF)
option(JSFS_WITH_NPU "Enable NPU components" OFF)
option(JSFS_WITH_PYTHON "Build python binding module" ON)
option(JSFS_BUILD_TESTS "Build unit tests" ON)

set(CMAKE_POSITION_INDEPENDENT_CODE ON)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  add_compile_options(-Wall -Wextra -Wpedantic)
endif()

add_subdirectory(src/common)
add_subdirectory(src/pool)
add_subdirectory(src/meta)
add_subdirectory(src/client)
add_subdirectory(src/control)
add_subdirectory(src/daemon)
add_subdirectory(tools)

if(JSFS_WITH_PYTHON)
  add_subdirectory(python)
endif()

if(JSFS_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
