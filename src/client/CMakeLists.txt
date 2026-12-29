cmake_minimum_required(VERSION 3.20)

add_library(jsfs_client STATIC
  session.cc
  fs_client.cc
  stream_mgr.cc
  cabi.cc
  npu/plan_builder.cc
  npu/npu_io.cc
)

target_include_directories(jsfs_client PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_SOURCE_DIR}/include
)
target_link_libraries(jsfs_client PUBLIC jsfs_meta jsfs_pool jsfs_control)
