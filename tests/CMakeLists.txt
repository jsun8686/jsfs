cmake_minimum_required(VERSION 3.20)

foreach(name gva layout_codec simu_pool layout superblock meta_access dir_tree extent_tree allocator repair)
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
set_tests_properties(jsfs.mf_pool PROPERTIES SKIP_RETURN_CODE 77)

add_executable(test_mf_device unit/test_mf_device.cc)
target_include_directories(test_mf_device PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/support
  ${CMAKE_CURRENT_SOURCE_DIR}/../src/pool/mf_adapter
)
target_link_libraries(test_mf_device PRIVATE jsfs_common jsfs_pool)
add_test(NAME jsfs.mf_device COMMAND test_mf_device)

add_executable(test_cabi unit/test_cabi.cc)
target_include_directories(test_cabi PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/support)
target_link_libraries(test_cabi PRIVATE jsfs_client jsfs_meta jsfs_pool jsfs_control)
add_test(NAME jsfs.cabi COMMAND test_cabi)

add_executable(test_control_store unit/test_control_store.cc)
target_include_directories(test_control_store PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/support)
target_link_libraries(test_control_store PRIVATE jsfs_control)
add_test(NAME jsfs.control_store COMMAND test_control_store)

add_executable(test_control_cluster unit/test_control_cluster.cc)
target_include_directories(test_control_cluster PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/support)
target_link_libraries(test_control_cluster PRIVATE jsfs_control)
add_test(NAME jsfs.control_cluster COMMAND test_control_cluster)

add_executable(test_control_lock unit/test_control_lock.cc)
target_include_directories(test_control_lock PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/support)
target_link_libraries(test_control_lock PRIVATE jsfs_control)
add_test(NAME jsfs.control_lock COMMAND test_control_lock)

add_executable(test_eid_conf unit/test_eid_conf.cc)
target_include_directories(test_eid_conf PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/support
  ${CMAKE_CURRENT_SOURCE_DIR}/../src/pool/mf_adapter
)
target_link_libraries(test_eid_conf PRIVATE jsfs_common jsfs_pool)
add_test(NAME jsfs.eid_conf COMMAND test_eid_conf)

add_executable(test_pool_service unit/test_pool_service.cc)
target_include_directories(test_pool_service PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/support)
target_link_libraries(test_pool_service PRIVATE jsfs_pool)
add_test(NAME jsfs.pool_service COMMAND test_pool_service)

if(TARGET jsfs_daemon)
  add_executable(it_fuse_posix integration/it_fuse_posix.cc)
  target_include_directories(it_fuse_posix PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/support)
  target_link_libraries(it_fuse_posix PRIVATE jsfs_common jsfs_control jsfs_pool)
  target_compile_definitions(it_fuse_posix PRIVATE
    JSFS_DAEMON_PATH="$<TARGET_FILE:jsfs_daemon>"
    JSFS_MKFS_PATH="$<TARGET_FILE:jsfs_mkfs>"
  )
  add_test(NAME jsfs.it_fuse_posix COMMAND it_fuse_posix)
  set_tests_properties(jsfs.it_fuse_posix PROPERTIES SKIP_RETURN_CODE 77)

  add_executable(it_sdk_fuse_interop integration/it_sdk_fuse_interop.cc)
  target_include_directories(it_sdk_fuse_interop PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/support)
  target_link_libraries(it_sdk_fuse_interop PRIVATE jsfs_client jsfs_control jsfs_pool)
  target_compile_definitions(it_sdk_fuse_interop PRIVATE
    JSFS_DAEMON_PATH="$<TARGET_FILE:jsfs_daemon>"
    JSFS_MKFS_PATH="$<TARGET_FILE:jsfs_mkfs>"
  )
  add_test(NAME jsfs.it_sdk_fuse_interop COMMAND it_sdk_fuse_interop)
  set_tests_properties(jsfs.it_sdk_fuse_interop PROPERTIES SKIP_RETURN_CODE 77)

  add_executable(it_control_interop integration/it_control_interop.cc)
  target_include_directories(it_control_interop PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/support)
  target_link_libraries(it_control_interop PRIVATE jsfs_client jsfs_control)
  target_compile_definitions(it_control_interop PRIVATE
    JSFS_DAEMON_PATH="$<TARGET_FILE:jsfs_daemon>"
    JSFS_MKFS_PATH="$<TARGET_FILE:jsfs_mkfs>"
  )
  add_test(NAME jsfs.it_control_interop COMMAND it_control_interop)
  set_tests_properties(jsfs.it_control_interop PROPERTIES SKIP_RETURN_CODE 77)
endif()

if(TARGET jsfs)
  add_executable(it_python integration/it_python.cc)
  target_include_directories(it_python PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/support
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/control/include
  )
  target_link_libraries(it_python PRIVATE jsfs_control jsfs_pool)
  target_compile_definitions(it_python PRIVATE
    JSFS_MKFS_PATH="$<TARGET_FILE:jsfs_mkfs>"
    JSFS_DAEMON_PATH="$<TARGET_FILE:jsfs_daemon>"
    JSFS_PYTHON_EXAMPLE="${CMAKE_SOURCE_DIR}/examples/py_training.py"
    JSFS_PYTHON_DIR="$<TARGET_FILE_DIR:jsfs>"
  )
  add_test(NAME jsfs.it_python COMMAND it_python)
  set_tests_properties(jsfs.it_python PROPERTIES SKIP_RETURN_CODE 77)
endif()

if(TARGET jsfs_bench)
  add_executable(it_bench integration/it_bench.cc)
  target_include_directories(it_bench PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/support)
  target_link_libraries(it_bench PRIVATE jsfs_common jsfs_control jsfs_pool)
  target_compile_definitions(it_bench PRIVATE
    JSFS_MKFS_PATH="$<TARGET_FILE:jsfs_mkfs>"
    JSFS_BENCH_PATH="$<TARGET_FILE:jsfs_bench>"
  )
  add_test(NAME jsfs.bench COMMAND it_bench)
  set_tests_properties(jsfs.bench PROPERTIES SKIP_RETURN_CODE 77)
endif()

if(TARGET mf_rank_probe)
  add_test(NAME jsfs.it_mf_pool_peer
           COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/integration/run_mf_pool_it.sh)
  set_tests_properties(jsfs.it_mf_pool_peer PROPERTIES SKIP_RETURN_CODE 77
    TIMEOUT 120)
endif()

add_test(NAME jsfs.deploy
         COMMAND bash ${CMAKE_SOURCE_DIR}/deploy/deploy_selftest.sh)
set_tests_properties(jsfs.deploy PROPERTIES SKIP_RETURN_CODE 77
  ENVIRONMENT "JSFS_BIN_DIR=${CMAKE_BINARY_DIR}")

add_test(NAME jsfs.pkg
         COMMAND bash ${CMAKE_SOURCE_DIR}/script/run_pkg_maker/pkg_selftest.sh)
set_tests_properties(jsfs.pkg PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
