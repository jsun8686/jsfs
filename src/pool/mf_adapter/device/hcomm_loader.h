#pragma once

#include <cstdint>
#include <string>

#include "hcomm_defs.h"
#include "status.h"

namespace jsfs::pool {

struct RtApi {
    int32_t (*aclrt_set_device)(int32_t) = nullptr;
    int32_t (*aclrt_malloc)(void**, size_t, int32_t) = nullptr;
    int32_t (*aclrt_free)(void*) = nullptr;
    int32_t (*aclrt_memset)(void*, size_t, int32_t, size_t) = nullptr;
    int32_t (*aclrt_memcpy)(void*, size_t, const void*, size_t, int32_t) = nullptr;
    int32_t (*aclrt_binary_load_from_file)(const char*, void*, void**) = nullptr;
    int32_t (*aclrt_binary_unload)(void*) = nullptr;
    int32_t (*aclrt_binary_get_function)(const void*, const char*, void**) = nullptr;
    int32_t (*aclrt_launch_kernel_with_host_args)(void*, uint32_t, void*, void*, void*, size_t,
                                                  void*, size_t) = nullptr;
};

struct HcommApi {
    int32_t (*endpoint_create)(const EndpointDesc*, void**) = nullptr;
    int32_t (*endpoint_destroy)(void*) = nullptr;
    int32_t (*mem_reg)(void*, const char*, const CommMem*, void**) = nullptr;
    int32_t (*mem_unreg)(void*, void*) = nullptr;
    int32_t (*mem_export)(void*, void*, void**, uint32_t*) = nullptr;
    int32_t (*mem_import)(void*, const void*, uint32_t, CommMem*) = nullptr;
    int32_t (*channel_create)(void*, CommEngine, HcommChannelDesc*, uint32_t, uint64_t*) = nullptr;
    int32_t (*channel_get_status)(const uint64_t*, uint32_t, int32_t*) = nullptr;
    int32_t (*channel_destroy)(const uint64_t*, uint32_t) = nullptr;
};

class RuntimeLibs {
public:
    static Status Load(const std::string& rt_lib, const std::string& hcomm_lib, RuntimeLibs* out);

    RtApi& rt();
    HcommApi& hcomm();

    void Close();

private:
    void* rt_lib_ = nullptr;
    void* hcomm_lib_ = nullptr;
    RtApi rt_{};
    HcommApi hcomm_{};
};

}  // namespace jsfs::pool
