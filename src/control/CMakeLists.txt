cmake_minimum_required(VERSION 3.20)

find_package(Threads REQUIRED)

add_library(jsfs_control STATIC
  src/frame.cc
  src/store_client.cc
  src/cluster.cc
  src/lock.cc
  src/mesh.cc
  store_service/kv_lease.cc
  store_service/store_service.cc
)

target_include_directories(jsfs_control PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_SOURCE_DIR}/include
)
target_link_libraries(jsfs_control PUBLIC jsfs_common Threads::Threads)

add_executable(jsfs_store store_service/server.cc)
target_link_libraries(jsfs_store PRIVATE jsfs_control)
