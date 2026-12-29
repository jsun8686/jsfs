#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>

#include "control_store.h"
#include "store_client.h"

namespace jsfs::control {

enum class LockMode : uint32_t {
    Shared = 1,
    Excl = 2,
};

class LockService;

class LockHandle {
public:
    ~LockHandle();

    uint64_t ino() const;
    uint64_t token() const;

private:
    friend class LockService;

    LockHandle(StoreClient* store, std::string key, uint64_t ino, uint64_t token,
               uint32_t ttl_ms);

    void RenewLoop();

    StoreClient* store_ = nullptr;
    std::string key_;
    uint64_t ino_ = 0;
    uint64_t token_ = 0;
    uint32_t ttl_ms_ = 0;
    std::atomic<bool> running_{true};
    std::thread renew_thread_;
};

class LockService {
public:
    explicit LockService(StoreClient* store);

    Status Acquire(uint64_t fsid, uint64_t ino, LockMode mode, uint32_t ttl_ms,
                   std::unique_ptr<LockHandle>* out);
    Status Release(std::unique_ptr<LockHandle> handle);

private:
    StoreClient* store_ = nullptr;
};

}  // namespace jsfs::control
