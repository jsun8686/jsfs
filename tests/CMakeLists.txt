cmake_minimum_required(VERSION 3.20)

foreach(name gva layout_codec pool_shm layout superblock meta_access dir_tree extent_tree allocator repair)
  add_executable(test_${name} unit/test_${name}.cc)
  target_include_directories(test_${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/support)
  target_link_libraries(test_${name} PRIVATE jsfs_common jsfs_pool jsfs_meta)
  add_test(NAME jsfs.${name} COMMAND test_${name})
endforeach()

add_test(NAME jsfs.mkfs
         COMMAND $<TARGET_FILE:jsfs_mkfs> --fsid 0x1234ABCD --world 4 --dram 268435456)
