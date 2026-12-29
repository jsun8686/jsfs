cmake_minimum_required(VERSION 3.20)

add_library(jsfs_pool_shm STATIC
  shm_pool_backend.cc
)

target_include_directories(jsfs_pool_shm PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(jsfs_pool_shm PUBLIC jsfs_pool_api jsfs_pool_service)
