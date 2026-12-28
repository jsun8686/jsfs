cmake_minimum_required(VERSION 3.20)

add_library(jsfs_common STATIC
  src/layout_codec.cc
)

target_include_directories(jsfs_common PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(jsfs_common PUBLIC cxx_std_20)
