cmake_minimum_required(VERSION 3.20)

add_library(jsfs_pool_mf STATIC
  mf_pool_backend.cc
)

target_include_directories(jsfs_pool_mf PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(jsfs_pool_mf PUBLIC jsfs_pool_api)
