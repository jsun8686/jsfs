#include "fs_client.h"
#include "cabi_internal.h"
#include "jsfs.h"
#include "npu_io.h"
#include "pool_backend.h"
#include "session.h"

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>

namespace {

std::mutex g_mutex;
jsfs::client::Session* g_session = nullptr;

int32_t MapStatus(const jsfs::Status& s)
{
    if (s.IsOk()) {
        return JSFS_OK;
    }
    return static_cast<int32_t>(s.code());
}

bool ParseStoreUrl(const char* url, std::string* host, uint16_t* port)
{
    if (url == nullptr || url[0] == '\0') {
        return false;
    }
    const char* colon = std::strchr(url, ':');
    if (colon == nullptr) {
        return false;
    }
    const size_t host_len = static_cast<size_t>(colon - url);
    if (host_len == 0 || host_len > 64) {
        return false;
    }
    char* end = nullptr;
    const unsigned long value = std::strtoul(colon + 1, &end, 10);
    if (end == nullptr || *end != '\0' || value == 0 || value > 0xFFFF) {
        return false;
    }
    host->assign(url, host_len);
    *port = static_cast<uint16_t>(value);
    return true;
}

}  // namespace

struct jsfs_file {
    std::unique_ptr<jsfs::client::File> impl;
};

extern "C" int32_t jsfs_init(const jsfs_config_t* cfg)
{
    if (cfg == nullptr) {
        return JSFS_EINVAL;
    }
    if (cfg->struct_size != sizeof(jsfs_config_t) || cfg->abi_version != JSFS_ABI_VERSION) {
        return JSFS_EINVAL;
    }
    std::lock_guard<std::mutex> guard(g_mutex);
    if (g_session != nullptr) {
        return JSFS_EBUSY;
    }

    jsfs::client::SessionConfig config;
    config.fsid = cfg->fsid;
    config.flags = cfg->flags;
    config.prefetch_bytes = cfg->prefetch_bytes;
    config.stream = cfg->stream;
    if (cfg->store_url[0] == '\0') {
        return JSFS_EINVAL;
    }
    if (!ParseStoreUrl(cfg->store_url, &config.store_host, &config.store_port)) {
        return JSFS_EINVAL;
    }

    std::unique_ptr<jsfs::client::Session> session;
    const jsfs::Status s = jsfs::client::Session::Create(config, &session);
    if (s.IsError()) {
        return MapStatus(s);
    }
    g_session = session.release();
    return JSFS_OK;
}

extern "C" void jsfs_uninit(void)
{
    std::lock_guard<std::mutex> guard(g_mutex);
    delete g_session;
    g_session = nullptr;
}

extern "C" int32_t jsfs_open(const char* path, uint32_t flags, const jsfs_open_options_t* opt,
                             jsfs_file_t** out)
{
    (void)opt;
    if (out == nullptr || path == nullptr) {
        return JSFS_EINVAL;
    }
    std::lock_guard<std::mutex> guard(g_mutex);
    if (g_session == nullptr) {
        return JSFS_EINVAL;
    }
    std::unique_ptr<jsfs::client::File> file;
    const jsfs::Status s =
        jsfs::client::File::Open(g_session, path, flags, &file);
    if (s.IsError()) {
        return MapStatus(s);
    }
    auto* wrapper = new jsfs_file();
    wrapper->impl = std::move(file);
    *out = wrapper;
    return JSFS_OK;
}

extern "C" int32_t jsfs_close(jsfs_file_t* file, uint32_t flags)
{
    if (file == nullptr) {
        return JSFS_EINVAL;
    }
    const jsfs::Status s = file->impl->Close(flags);
    delete file;
    return MapStatus(s);
}

extern "C" int32_t jsfs_submit(jsfs_file_t* file, const jsfs_io_batch_t* batch, void* stream)
{
    if (file == nullptr) {
        return JSFS_EINVAL;
    }
    if (batch == nullptr) {
        return JSFS_EINVAL;
    }
    const jsfs::Status s = jsfs::client::SubmitBatch(file->impl.get(), batch->segs, batch->count,
                                                     batch->addr_type, stream);
    return MapStatus(s);
}

extern "C" int32_t jsfs_prepare_write(jsfs_file_t* file, uint64_t offset, uint64_t length)
{
    if (file == nullptr) {
        return JSFS_EINVAL;
    }
    const jsfs::Status s = file->impl->PrepareWrite(offset, length);
    return MapStatus(s);
}

extern "C" int32_t jsfs_commit(jsfs_file_t* file, uint32_t flags)
{
    (void)flags;
    if (file == nullptr) {
        return JSFS_EINVAL;
    }
    const jsfs::Status s = file->impl->Commit();
    return MapStatus(s);
}

extern "C" int32_t jsfs_refresh(jsfs_file_t* file, uint64_t expected_layout)
{
    if (file == nullptr) {
        return JSFS_EINVAL;
    }
    bool changed = false;
    const jsfs::Status s = file->impl->Refresh(expected_layout, &changed);
    return MapStatus(s);
}

extern "C" int32_t jsfs_register_buffer(void* ptr, uint64_t size, uint32_t addr_type)
{
    if (ptr == nullptr || size == 0) {
        return JSFS_EINVAL;
    }
    if (addr_type != JSFS_ADDR_HOST && addr_type != JSFS_ADDR_DEVICE) {
        return JSFS_EINVAL;
    }
    std::lock_guard<std::mutex> guard(g_mutex);
    if (g_session == nullptr) {
        return JSFS_EINVAL;
    }
    const jsfs::pool::AddrType type = addr_type == JSFS_ADDR_HOST
                                          ? jsfs::pool::AddrType::kHost
                                          : jsfs::pool::AddrType::kDevice;
    const jsfs::Status s = g_session->backend()->RegisterBuffer(ptr, size, type);
    return MapStatus(s);
}

extern "C" int32_t jsfs_unregister_buffer(void* ptr)
{
    if (ptr == nullptr) {
        return JSFS_EINVAL;
    }
    std::lock_guard<std::mutex> guard(g_mutex);
    if (g_session == nullptr) {
        return JSFS_EINVAL;
    }
    const jsfs::Status s = g_session->backend()->UnregisterBuffer(ptr);
    return MapStatus(s);
}

namespace jsfs::client {

Session* CabiSession()
{
    std::lock_guard<std::mutex> guard(g_mutex);
    return g_session;
}

}  // namespace jsfs::client
