cmake_minimum_required(VERSION 3.20)

find_package(Threads REQUIRED)

add_library(jsfs_pool_service STATIC
  pool_server.cc
  poold_client.cc
  src/far_device.cc
)

target_include_directories(jsfs_pool_service PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_SOURCE_DIR}/src/pool/include
)
target_link_libraries(jsfs_pool_service PUBLIC jsfs_control Threads::Threads ${CMAKE_DL_LIBS})

add_executable(jsfs_poold main.cc)
target_link_libraries(jsfs_poold PRIVATE jsfs_pool_service)
