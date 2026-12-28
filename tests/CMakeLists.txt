cmake_minimum_required(VERSION 3.20)

foreach(name gva layout_codec pool_shm layout superblock meta_access dir_tree extent_tree allocator repair)
  add_executable(test_${name} unit/test_${name}.cc)
  target_include_directories(test_${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/support)
  target_link_libraries(test_${name} PRIVATE jsfs_common jsfs_pool jsfs_meta)
  add_test(NAME jsfs.${name} COMMAND test_${name})
endforeach()

add_executable(test_mf_pool unit/test_mf_pool.cc)
target_include_directories(test_mf_pool PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/support
  ${CMAKE_CURRENT_SOURCE_DIR}/../src/pool/mf_adapter
)
target_link_libraries(test_mf_pool PRIVATE jsfs_common jsfs_pool)
add_test(NAME jsfs.mf_pool COMMAND test_mf_pool)

add_executable(test_mf_device unit/test_mf_device.cc)
target_include_directories(test_mf_device PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/support
  ${CMAKE_CURRENT_SOURCE_DIR}/../src/pool/mf_adapter
)
target_link_libraries(test_mf_device PRIVATE jsfs_common jsfs_pool)
add_test(NAME jsfs.mf_device COMMAND test_mf_device)

add_executable(test_cabi unit/test_cabi.cc)
target_include_directories(test_cabi PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/support)
target_link_libraries(test_cabi PRIVATE jsfs_client jsfs_meta jsfs_pool)
add_test(NAME jsfs.cabi COMMAND test_cabi)

if(TARGET jsfs_daemon)
  add_executable(it_fuse_posix integration/it_fuse_posix.cc)
  target_include_directories(it_fuse_posix PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/support)
  target_compile_definitions(it_fuse_posix PRIVATE
    JSFS_DAEMON_PATH="$<TARGET_FILE:jsfs_daemon>"
    JSFS_MKFS_PATH="$<TARGET_FILE:jsfs_mkfs>"
  )
  add_test(NAME jsfs.it_fuse_posix COMMAND it_fuse_posix)
  set_tests_properties(jsfs.it_fuse_posix PROPERTIES SKIP_RETURN_CODE 77)

  add_executable(it_sdk_fuse_interop integration/it_sdk_fuse_interop.cc)
  target_include_directories(it_sdk_fuse_interop PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/support)
  target_link_libraries(it_sdk_fuse_interop PRIVATE jsfs_client)
  target_compile_definitions(it_sdk_fuse_interop PRIVATE
    JSFS_DAEMON_PATH="$<TARGET_FILE:jsfs_daemon>"
    JSFS_MKFS_PATH="$<TARGET_FILE:jsfs_mkfs>"
  )
  add_test(NAME jsfs.it_sdk_fuse_interop COMMAND it_sdk_fuse_interop)
  set_tests_properties(jsfs.it_sdk_fuse_interop PROPERTIES SKIP_RETURN_CODE 77)
endif()

add_test(NAME jsfs.mkfs
         COMMAND $<TARGET_FILE:jsfs_mkfs> --fsid 0x1234ABCD --world 4 --dram 268435456)
