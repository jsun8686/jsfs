cmake_minimum_required(VERSION 3.20)

foreach(name gva layout_codec pool_shm)
  add_executable(test_${name} unit/test_${name}.cc)
  target_include_directories(test_${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/support)
  target_link_libraries(test_${name} PRIVATE jsfs_common jsfs_pool)
  add_test(NAME jsfs.${name} COMMAND test_${name})
endforeach()
