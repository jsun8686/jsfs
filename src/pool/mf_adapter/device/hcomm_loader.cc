#include "hcomm_loader.h"

#include <dlfcn.h>

#include <cstring>

namespace jsfs::pool {

namespace {

template <typename T>
Status Sym(void* lib, const char* name, T* out)
{
    auto fn = reinterpret_cast<T>(dlsym(lib, name));
    if (fn == nullptr) {
        return Status::Error(Code::Enodev, std::string("dlsym ") + name + " failed");
    }
    *out = fn;
    return Status::Ok();
}

}  // namespace

Status RuntimeLibs::Load(const std::string& rt_lib, const std::string& hcomm_lib, RuntimeLibs* out)
{
    if (out == nullptr) {
        return Status::Error(Code::Einval, "invalid args");
    }
    RuntimeLibs libs;
    libs.rt_lib_ = dlopen(rt_lib.c_str(), RTLD_NOW | RTLD_GLOBAL);
    if (libs.rt_lib_ == nullptr) {
        return Status::Error(Code::Enodev, std::string("dlopen rt failed: ") + dlerror());
    }
    libs.hcomm_lib_ = dlopen(hcomm_lib.c_str(), RTLD_NOW | RTLD_GLOBAL);
    if (libs.hcomm_lib_ == nullptr) {
        dlclose(libs.rt_lib_);
        libs.rt_lib_ = nullptr;
        return Status::Error(Code::Enodev, std::string("dlopen hcomm failed: ") + dlerror());
    }

    Status s = Sym(libs.rt_lib_, "aclrtSetDevice", &libs.rt_.aclrt_set_device);
    if (s.IsError()) {
        libs.Close();
        return s;
    }
    s = Sym(libs.rt_lib_, "aclrtMalloc", &libs.rt_.aclrt_malloc);
    if (s.IsError()) {
        libs.Close();
        return s;
    }
    s = Sym(libs.rt_lib_, "aclrtFree", &libs.rt_.aclrt_free);
    if (s.IsError()) {
        libs.Close();
        return s;
    }
    s = Sym(libs.rt_lib_, "aclrtMemset", &libs.rt_.aclrt_memset);
    if (s.IsError()) {
        libs.Close();
        return s;
    }
    s = Sym(libs.rt_lib_, "aclrtMemcpy", &libs.rt_.aclrt_memcpy);
    if (s.IsError()) {
        libs.Close();
        return s;
    }
    s = Sym(libs.rt_lib_, "aclrtBinaryLoadFromFile", &libs.rt_.aclrt_binary_load_from_file);
    if (s.IsError()) {
        libs.Close();
        return s;
    }
    s = Sym(libs.rt_lib_, "aclrtBinaryUnLoad", &libs.rt_.aclrt_binary_unload);
    if (s.IsError()) {
        libs.Close();
        return s;
    }
    s = Sym(libs.rt_lib_, "aclrtBinaryGetFunction", &libs.rt_.aclrt_binary_get_function);
    if (s.IsError()) {
        libs.Close();
        return s;
    }
    s = Sym(libs.rt_lib_, "aclrtLaunchKernelWithHostArgs",
            &libs.rt_.aclrt_launch_kernel_with_host_args);
    if (s.IsError()) {
        libs.Close();
        return s;
    }

    s = Sym(libs.hcomm_lib_, "HcommEndpointCreate", &libs.hcomm_.endpoint_create);
    if (s.IsError()) {
        libs.Close();
        return s;
    }
    s = Sym(libs.hcomm_lib_, "HcommEndpointDestroy", &libs.hcomm_.endpoint_destroy);
    if (s.IsError()) {
        libs.Close();
        return s;
    }
    s = Sym(libs.hcomm_lib_, "HcommMemReg", &libs.hcomm_.mem_reg);
    if (s.IsError()) {
        libs.Close();
        return s;
    }
    s = Sym(libs.hcomm_lib_, "HcommMemUnreg", &libs.hcomm_.mem_unreg);
    if (s.IsError()) {
        libs.Close();
        return s;
    }
    s = Sym(libs.hcomm_lib_, "HcommMemExport", &libs.hcomm_.mem_export);
    if (s.IsError()) {
        libs.Close();
        return s;
    }
    s = Sym(libs.hcomm_lib_, "HcommMemImport", &libs.hcomm_.mem_import);
    if (s.IsError()) {
        libs.Close();
        return s;
    }
    s = Sym(libs.hcomm_lib_, "HcommChannelCreate", &libs.hcomm_.channel_create);
    if (s.IsError()) {
        libs.Close();
        return s;
    }
    s = Sym(libs.hcomm_lib_, "HcommChannelGetStatus", &libs.hcomm_.channel_get_status);
    if (s.IsError()) {
        libs.Close();
        return s;
    }
    s = Sym(libs.hcomm_lib_, "HcommChannelDestroy", &libs.hcomm_.channel_destroy);
    if (s.IsError()) {
        libs.Close();
        return s;
    }

    *out = std::move(libs);
    return Status::Ok();
}

RtApi& RuntimeLibs::rt()
{
    return rt_;
}

HcommApi& RuntimeLibs::hcomm()
{
    return hcomm_;
}

void RuntimeLibs::Close()
{
    if (hcomm_lib_ != nullptr) {
        dlclose(hcomm_lib_);
        hcomm_lib_ = nullptr;
    }
    if (rt_lib_ != nullptr) {
        dlclose(rt_lib_);
        rt_lib_ = nullptr;
    }
    rt_ = RtApi{};
    hcomm_ = HcommApi{};
}

}  // namespace jsfs::pool
