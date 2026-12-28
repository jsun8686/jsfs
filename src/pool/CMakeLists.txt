cmake_minimum_required(VERSION 3.20)

add_library(jsfs_pool_api INTERFACE)
target_include_directories(jsfs_pool_api INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(jsfs_pool_api INTERFACE jsfs_common)

add_subdirectory(posix_shm_adapter)
add_subdirectory(mf_adapter)

add_library(jsfs_pool STATIC
  src/pool_registry.cc
)
target_link_libraries(jsfs_pool PUBLIC jsfs_pool_api PRIVATE jsfs_pool_shm jsfs_pool_mf)

if(JSFS_WITH_MF)
  target_compile_definitions(jsfs_pool PRIVATE JSFS_WITH_MF=1)
endif()
