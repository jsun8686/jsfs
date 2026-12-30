cmake_minimum_required(VERSION 3.20)

add_library(jsfs_pool_mf STATIC
  mf_pool_backend.cc
  device/hcomm_loader.cc
  device/device_wheel.cc
  device/eid_conf.cc
)

target_include_directories(jsfs_pool_mf PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${CMAKE_CURRENT_SOURCE_DIR}/device
)
target_link_libraries(jsfs_pool_mf PUBLIC jsfs_pool_api jsfs_pool_service)

if(JSFS_WITH_MF)
  if(NOT DEFINED ENV{ASCEND_HOME_PATH})
    message(FATAL_ERROR
      "JSFS_WITH_MF=ON but ASCEND_HOME_PATH is not set, "
      "point it to the CANN root and reconfigure")
  endif()
  set(CANN_ROOT "$ENV{ASCEND_HOME_PATH}")
  set(ASCCOMM_INC "${CANN_ROOT}/asc/include/comm_api/aicore")
  if(EXISTS "${ASCCOMM_INC}/asccomm/asccomm_host.h")
    set(_CANN_HOST_INC "")
    foreach(_dir
        "${CANN_ROOT}/asc/include/comm_api/aicore"
        "${CANN_ROOT}/asc/include/comm_api"
        "${CANN_ROOT}/aarch64-linux/pkg_inc"
        "${CANN_ROOT}/aarch64-linux/include"
        "${CANN_ROOT}/aarch64-linux/include/hcomm"
        "${CANN_ROOT}/x86_64-linux/pkg_inc"
        "${CANN_ROOT}/x86_64-linux/include"
        "${CANN_ROOT}/x86_64-linux/include/hcomm"
        "${CANN_ROOT}/include")
      if(EXISTS "${_dir}")
        list(APPEND _CANN_HOST_INC "${_dir}")
      endif()
    endforeach()
    target_include_directories(jsfs_pool_mf PRIVATE ${_CANN_HOST_INC})
    target_compile_definitions(jsfs_pool_mf PRIVATE JSFS_MF_CANN=1)
    if(EXISTS "${CANN_ROOT}/lib64/libascendcl.so")
      target_link_libraries(jsfs_pool_mf PRIVATE ${CANN_ROOT}/lib64/libascendcl.so)
    elseif(EXISTS "${CANN_ROOT}/runtime/lib64/libascendcl.so")
      target_link_libraries(jsfs_pool_mf PRIVATE ${CANN_ROOT}/runtime/lib64/libascendcl.so)
    elseif(EXISTS "${CANN_ROOT}/lib64/stub/libascendcl.so")
      target_link_libraries(jsfs_pool_mf PRIVATE ${CANN_ROOT}/lib64/stub/libascendcl.so)
    endif()

    set(ASCCOMM_KERNEL_INC "${CANN_ROOT}/asc/include/comm_api/aicore")
    set(ASCENDC_CMAKE "${CANN_ROOT}/tools/tikcpp/ascendc_kernel_cmake/ascendc.cmake")
    if(EXISTS ${ASCENDC_CMAKE} AND EXISTS "${ASCCOMM_KERNEL_INC}/asccomm/asccomm.h")
      if(NOT DEFINED SOC_VERSION)
        set(SOC_VERSION "ascend950pr_9599" CACHE STRING "SoC version for ascendc fatbin build")
      endif()
      if(NOT DEFINED ASCEND_CANN_PACKAGE_PATH)
        if(DEFINED ENV{ASCEND_CANN_PACKAGE_PATH})
          set(ASCEND_CANN_PACKAGE_PATH "$ENV{ASCEND_CANN_PACKAGE_PATH}")
        else()
          set(ASCEND_CANN_PACKAGE_PATH "${CANN_ROOT}")
        endif()
      endif()
      include(${ASCENDC_CMAKE})
      ascendc_fatbin_library(mf_kernel
        ${CMAKE_CURRENT_SOURCE_DIR}/kernels/mf_batch_simt.cpp
      )
      if(COMMAND ascendc_include_directories)
        ascendc_include_directories(mf_kernel PRIVATE
          ${CMAKE_CURRENT_SOURCE_DIR}/kernels
          ${ASCCOMM_KERNEL_INC}
          ${CANN_ROOT}/include
        )
      endif()
    else()
      message(FATAL_ERROR
        "CANN toolchain or asccomm kernel headers not found: the mf kernel fatbin "
        "is mandatory on device (JSFS_MF_FATBIN), check ASCEND_HOME_PATH")
    endif()
  else()
    target_compile_definitions(jsfs_pool_mf PRIVATE JSFS_MF_CANN=0)
    message(WARNING
      "asccomm host headers not found, device wheel keeps the dlsym channel path "
      "and the mf kernel fatbin will not be built")
  endif()
else()
  target_compile_definitions(jsfs_pool_mf PRIVATE JSFS_MF_CANN=0)
endif()
