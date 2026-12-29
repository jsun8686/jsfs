cmake_minimum_required(VERSION 3.20)

add_executable(jsfs_mkfs mkfs.cc)
target_link_libraries(jsfs_mkfs PRIVATE jsfs_meta jsfs_pool jsfs_control)

add_executable(jsfs_bench jsfs_bench.cc)
target_link_libraries(jsfs_bench PRIVATE jsfs_client)
