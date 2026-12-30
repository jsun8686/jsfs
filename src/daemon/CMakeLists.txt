cmake_minimum_required(VERSION 3.20)

find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
  pkg_check_modules(FUSE3 QUIET fuse3)
endif()

if(NOT FUSE3_FOUND)
  message(FATAL_ERROR
    "fuse3 not found: jsfs_daemon is a required component, "
    "install libfuse3-dev (fuse3 pkg-config) and reconfigure")
endif()

add_executable(jsfs_daemon
  daemon_core.cc
  inode_cache.cc
  data_host.cc
  fuse_ops.cc
  invalidator.cc
  main.cc
)

target_include_directories(jsfs_daemon PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(jsfs_daemon PRIVATE jsfs_meta jsfs_pool jsfs_control ${FUSE3_LIBRARIES})
target_include_directories(jsfs_daemon PRIVATE ${FUSE3_INCLUDE_DIRS})
target_compile_options(jsfs_daemon PRIVATE ${FUSE3_CFLAGS_OTHER})
target_compile_definitions(jsfs_daemon PRIVATE FUSE_USE_VERSION=31)
