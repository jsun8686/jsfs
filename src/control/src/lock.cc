#include "lock.h"

#include <chrono>
#include <cstdio>

namespace jsfs::control {

LockHandle::LockHandle(StoreClient* store, std::string key, uint64_t ino, uint64_t token,
                       uint32_t ttl_ms)
    : store_(store), key_(std::move(key)), ino_(ino), token_(token), ttl_ms_(ttl_ms)
{
    renew_thread_ = std::thread([this] { RenewLoop(); });
}

LockHandle::~LockHandle()
{
    running_.store(false);
    if (renew_thread_.joinable()) {
        renew_thread_.join();
    }
}

uint64_t LockHandle::ino() const
{
    return ino_;
}

uint64_t LockHandle::token() const
{
    return token_;
}

void LockHandle::RenewLoop()
{
    const uint32_t interval = ttl_ms_ / 3 == 0 ? 1 : ttl_ms_ / 3;
    while (running_.load()) {
        for (uint32_t waited = 0; waited < interval && running_.load(); waited += 20) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        if (!running_.load()) {
            break;
        }
        const Status s = store_->Renew(key_, token_, ttl_ms_);
        if (s.IsError()) {
            break;
        }
    }
}

LockService::LockService(StoreClient* store) : store_(store) {}

Status LockService::Acquire(uint64_t fsid, uint64_t ino, LockMode mode, uint32_t ttl_ms,
                            std::unique_ptr<LockHandle>* out)
{
    if (mode != LockMode::Excl) {
        return Status::Error(Code::Einval, "shared mode not supported");
    }
    char key[80];
    std::snprintf(key, sizeof(key), "lock:%016llx:%llu",
                  static_cast<unsigned long long>(fsid), static_cast<unsigned long long>(ino));
    uint64_t token = 0;
    Status s = store_->Lease(key, ttl_ms, &token);
    if (s.IsError()) {
        return s;
    }
    out->reset(new LockHandle(store_, key, ino, token, ttl_ms));
    return Status::Ok();
}

Status LockService::Release(std::unique_ptr<LockHandle> handle)
{
    if (handle == nullptr) {
        return Status::Error(Code::Einval, "null handle");
    }
    handle->running_.store(false);
    const uint64_t token = handle->token_;
    const std::string key = handle->key_;
    const Status s = store_->Release(key, token);
    if (handle->renew_thread_.joinable()) {
        handle->renew_thread_.join();
    }
    handle.reset();
    return s;
}

}  // namespace jsfs::control
