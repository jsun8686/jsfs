cmake_minimum_required(VERSION 3.20)

find_package(Python3 COMPONENTS Interpreter Development QUIET)
if(NOT Python3_Development_FOUND)
  message(STATUS "python3 development not found, jsfs python module not built")
  return()
endif()

list(APPEND CMAKE_PREFIX_PATH
  "/usr/lib/python3/dist-packages/pybind11/share/cmake"
)
find_package(pybind11 CONFIG QUIET)
if(NOT pybind11_FOUND)
  message(STATUS "pybind11 not found, jsfs python module not built")
  return()
endif()

pybind11_add_module(jsfs jsfs_module.cc)
target_include_directories(jsfs PRIVATE
  ${CMAKE_SOURCE_DIR}/src/client/include
  ${CMAKE_SOURCE_DIR}/src/common/include
  ${CMAKE_SOURCE_DIR}/src/pool/include
  ${CMAKE_SOURCE_DIR}/src/pool/mf_adapter
  ${CMAKE_SOURCE_DIR}/src/pool/mf_adapter/device
  ${CMAKE_SOURCE_DIR}/src/control/include
  ${CMAKE_SOURCE_DIR}/include
)
target_link_libraries(jsfs PRIVATE jsfs_client)
