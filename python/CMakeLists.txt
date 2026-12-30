cmake_minimum_required(VERSION 3.20)

find_package(Python3 COMPONENTS Interpreter Development QUIET)
if(NOT Python3_Development_FOUND)
  message(FATAL_ERROR
    "python3 development not found but JSFS_WITH_PYTHON=ON, "
    "install python3-dev and pybind11, or configure with -DJSFS_WITH_PYTHON=OFF")
endif()

list(APPEND CMAKE_PREFIX_PATH
  "/usr/lib/python3/dist-packages/pybind11/share/cmake"
)
find_package(pybind11 CONFIG QUIET)
if(NOT pybind11_FOUND)
  message(FATAL_ERROR
    "pybind11 not found but JSFS_WITH_PYTHON=ON, "
    "install python3-pybind11, or configure with -DJSFS_WITH_PYTHON=OFF")
endif()

pybind11_add_module(jsfs jsfs_module.cc)
target_include_directories(jsfs PRIVATE
  ${CMAKE_SOURCE_DIR}/include
)
target_link_libraries(jsfs PRIVATE jsfs_client)
