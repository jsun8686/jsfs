cmake_minimum_required(VERSION 3.20)

find_package(Python3 COMPONENTS Interpreter Development QUIET)
if(NOT Python3_Development_FOUND)
  message(FATAL_ERROR
    "python3 development not found but JSFS_WITH_PYTHON=ON, "
    "install python3-dev and pybind11, or configure with -DJSFS_WITH_PYTHON=OFF")
endif()

execute_process(
  COMMAND ${Python3_EXECUTABLE} -m pybind11 --cmakedir
  RESULT_VARIABLE _pybind11_rc
  OUTPUT_VARIABLE _pybind11_dir
  OUTPUT_STRIP_TRAILING_WHITESPACE
  ERROR_QUIET
)
if(NOT _pybind11_rc EQUAL 0)
  message(FATAL_ERROR
    "pybind11 not importable by ${Python3_EXECUTABLE}, "
    "run: ${Python3_EXECUTABLE} -m pip install pybind11")
endif()

find_package(pybind11 CONFIG QUIET PATHS ${_pybind11_dir} NO_DEFAULT_PATH)
if(NOT pybind11_FOUND)
  message(FATAL_ERROR
    "pybind11 cmake config not found at ${_pybind11_dir}")
endif()

if(Python3_VERSION VERSION_GREATER_EQUAL "3.12" AND pybind11_VERSION VERSION_LESS "2.11.2")
  message(FATAL_ERROR
    "pybind11 ${pybind11_VERSION} does not support Python ${Python3_VERSION}, "
    "run: ${Python3_EXECUTABLE} -m pip install 'pybind11>=2.11.2'")
endif()

pybind11_add_module(jsfs jsfs_module.cc)
target_include_directories(jsfs PRIVATE
  ${CMAKE_SOURCE_DIR}/include
)
target_link_libraries(jsfs PRIVATE jsfs_client)
