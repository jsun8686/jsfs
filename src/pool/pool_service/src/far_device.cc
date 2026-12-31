#include "far_device.h"

#include <dlfcn.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "log.h"

namespace jsfs::pool {

namespace {

constexpr uint32_t kHostMemMapDev = 3;

struct FarCommMem {
    uint32_t type;
    uint32_t reserved;
    void* addr;
    uint64_t size;
};

using HalHostRegisterFn = int32_t (*)(void*, uint64_t, uint32_t, uint32_t, void**);
using HalHostUnregisterExFn = int32_t (*)(void*, uint32_t, uint32_t);
using EndpointCreateFn = int32_t (*)(void*, void**);
using MemRegFn = int32_t (*)(void*, const char*, const FarCommMem*, void**);
using MemUnregFn = int32_t (*)(void*, void*);
using MemExportFn = int32_t (*)(void*, void*, void**, uint32_t*);

struct Registered {
    void* va = nullptr;
    void* hal_dva = nullptr;
    void* endpoint = nullptr;
    void* handle = nullptr;
};

}  // namespace

class HalFarDevice final : public IFarDevice {
public:
    ~HalFarDevice() override
    {
        Shutdown();
    }

    Status Load(const std::string& rt_lib, const std::string& hcomm_lib,
                const std::string& hal_lib, uint32_t device_id)
    {
        std::lock_guard<std::mutex> guard(mutex_);
        if (inited_) {
            return Status::Ok();
        }
        device_id_ = device_id;
        if (device_id_ == 0xFFFFFFFFu) {
            return Status::Error(Code::Enodev, "far device id required");
        }
        rt_lib_ = dlopen(rt_lib.c_str(), RTLD_NOW | RTLD_GLOBAL);
        if (rt_lib_ == nullptr) {
            return Status::Error(Code::Enodev, "dlopen rt failed");
        }
        hcomm_lib_ = dlopen(hcomm_lib.c_str(), RTLD_NOW | RTLD_GLOBAL);
        if (hcomm_lib_ == nullptr) {
            return Status::Error(Code::Enodev, "dlopen hcomm failed");
        }
        hal_lib_ = dlopen(hal_lib.c_str(), RTLD_NOW | RTLD_NODELETE);
        if (hal_lib_ == nullptr) {
            return Status::Error(Code::Enodev, "dlopen hal failed");
        }
        hal_register_ = reinterpret_cast<HalHostRegisterFn>(
            dlsym(hal_lib_, "halHostRegister"));
        hal_unregister_ = reinterpret_cast<HalHostUnregisterExFn>(
            dlsym(hal_lib_, "halHostUnregisterEx"));
        endpoint_create_ =
            reinterpret_cast<EndpointCreateFn>(dlsym(hcomm_lib_, "HcommEndpointCreate"));
        mem_reg_ = reinterpret_cast<MemRegFn>(dlsym(hcomm_lib_, "HcommMemReg"));
        mem_unreg_ = reinterpret_cast<MemUnregFn>(dlsym(hcomm_lib_, "HcommMemUnreg"));
        mem_export_ = reinterpret_cast<MemExportFn>(dlsym(hcomm_lib_, "HcommMemExport"));
        if (hal_register_ == nullptr || hal_unregister_ == nullptr ||
            endpoint_create_ == nullptr || mem_reg_ == nullptr || mem_unreg_ == nullptr ||
            mem_export_ == nullptr) {
            return Status::Error(Code::Enodev, "far device symbols missing");
        }
        if (CreateEndpoint() != 0) {
            return Status::Error(Code::Enodev, "far endpoint create failed");
        }
        inited_ = true;
        return Status::Ok();
    }

    Status RegisterHostSegment(void* base, uint64_t size, std::vector<uint8_t>* desc) override
    {
        std::lock_guard<std::mutex> guard(mutex_);
        if (!inited_ || base == nullptr || size == 0 || desc == nullptr) {
            return Status::Error(Code::Enodev, "far device not inited");
        }
        void* dva = nullptr;
        if (hal_register_(base, size, kHostMemMapDev, device_id_, &dva) != 0 || dva == nullptr) {
            return Status::Error(Code::Enodev, "halHostRegister failed");
        }
        FarCommMem mem{};
        mem.type = 0;
        mem.reserved = 0;
        mem.addr = dva;
        mem.size = size;
        void* handle = nullptr;
        if (mem_reg_(endpoint_, "jsfs_far_seg", &mem, &handle) != 0 || handle == nullptr) {
            hal_unregister_(base, device_id_, kHostMemMapDev);
            return Status::Error(Code::Enodev, "HcommMemReg failed");
        }
        void* raw = nullptr;
        uint32_t len = 0;
        if (mem_export_(endpoint_, handle, &raw, &len) != 0 || raw == nullptr || len == 0) {
            mem_unreg_(endpoint_, handle);
            hal_unregister_(base, device_id_, kHostMemMapDev);
            return Status::Error(Code::Enodev, "HcommMemExport failed");
        }
        desc->assign(static_cast<const uint8_t*>(raw), static_cast<const uint8_t*>(raw) + len);
        registered_.push_back(Registered{base, dva, endpoint_, handle});
        return Status::Ok();
    }

    Status Shutdown() override
    {
        std::lock_guard<std::mutex> guard(mutex_);
        if (!inited_) {
            return Status::Ok();
        }
        for (auto it = registered_.rbegin(); it != registered_.rend(); ++it) {
            mem_unreg_(it->endpoint, it->handle);
            hal_unregister_(it->va, device_id_, kHostMemMapDev);
        }
        registered_.clear();
        if (rt_lib_ != nullptr) {
            dlclose(rt_lib_);
            rt_lib_ = nullptr;
        }
        if (hcomm_lib_ != nullptr) {
            dlclose(hcomm_lib_);
            hcomm_lib_ = nullptr;
        }
        if (hal_lib_ != nullptr) {
            dlclose(hal_lib_);
            hal_lib_ = nullptr;
        }
        inited_ = false;
        return Status::Ok();
    }

private:
    int CreateEndpoint()
    {
        if (endpoint_create_(&endpoint_desc_, &endpoint_) != 0 || endpoint_ == nullptr) {
            return -1;
        }
        return 0;
    }

    std::mutex mutex_;
    bool inited_ = false;
    uint32_t device_id_ = 0xFFFFFFFFu;
    void* rt_lib_ = nullptr;
    void* hcomm_lib_ = nullptr;
    void* hal_lib_ = nullptr;
    void* endpoint_ = nullptr;
    uint8_t endpoint_desc_[512]{};
    std::vector<Registered> registered_;
    HalHostRegisterFn hal_register_ = nullptr;
    HalHostUnregisterExFn hal_unregister_ = nullptr;
    EndpointCreateFn endpoint_create_ = nullptr;
    MemRegFn mem_reg_ = nullptr;
    MemUnregFn mem_unreg_ = nullptr;
    MemExportFn mem_export_ = nullptr;
};

std::string EnvOr(const char* name, const char* fallback)
{
    const char* value = std::getenv(name);
    if (value != nullptr && value[0] != '\0') {
        return value;
    }
    return fallback;
}

IFarDevice* CreateFarDevice()
{
    const char* device_env = std::getenv("JSFS_DEVICE_ID");
    if (device_env == nullptr || device_env[0] == '\0') {
        return nullptr;
    }
    const uint32_t device_id = static_cast<uint32_t>(std::strtoul(device_env, nullptr, 0));
    auto* device = new HalFarDevice();
    const Status s = device->Load(EnvOr("JSFS_RT_LIB", "libascendcl.so"),
                                  EnvOr("JSFS_HCOMM_LIB", "libhcomm.so"),
                                  EnvOr("JSFS_HAL_LIB", "libascend_hal.so"), device_id);
    if (s.IsError()) {
        JSFS_LOG_ERROR("poold", "far device unavailable: %s", s.message().c_str());
        delete device;
        return nullptr;
    }
    return device;
}

}  // namespace jsfs::pool
