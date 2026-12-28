cmake_minimum_required(VERSION 3.20)

add_library(jsfs_meta STATIC
  src/layout.cc
  src/meta_access.cc
  src/allocator.cc
  src/superblock.cc
  src/dir_tree.cc
  src/extent_tree.cc
  src/repair.cc
)

target_include_directories(jsfs_meta PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(jsfs_meta PUBLIC jsfs_pool_api)
