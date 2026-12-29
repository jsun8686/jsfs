#pragma once

#include <cstdint>
#include <functional>
#include <string>

#include "status.h"

namespace jsfs::control {

using WatchCb = std::function<void(const std::string& key, const std::string& value)>;

class IControlStore {
public:
    virtual ~IControlStore() = default;

    virtual Status Get(const std::string& key, std::string* value) = 0;
    virtual Status Set(const std::string& key, const std::string& value) = 0;
    virtual Status Cas(const std::string& key, const std::string& expect,
                       const std::string& value) = 0;
    virtual Status Lease(const std::string& key, uint32_t ttl_ms, uint64_t* token) = 0;
    virtual Status Renew(const std::string& key, uint64_t token, uint32_t ttl_ms) = 0;
    virtual Status Watch(const std::string& prefix, WatchCb cb) = 0;
};

}  // namespace jsfs::control
