#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace jsfs::control {

class KvLease {
public:
    struct Entry {
        std::string value;
        uint64_t token = 0;
        uint64_t expire_ms = 0;
    };

    uint32_t Get(const std::string& key, uint64_t now, std::string* out);
    uint32_t Set(const std::string& key, const std::string& value);
    uint32_t Cas(const std::string& key, const std::string& expect, const std::string& value,
                 uint64_t now);
    uint32_t Lease(const std::string& key, uint32_t ttl_ms, uint64_t now,
                   const std::string& value, uint64_t* token);
    uint32_t Renew(const std::string& key, uint64_t token, uint32_t ttl_ms, uint64_t now);
    uint32_t Release(const std::string& key, uint64_t token, uint64_t now);
    uint32_t Scan(const std::string& prefix, uint64_t now,
                  std::vector<std::pair<std::string, std::string>>* out);
    size_t Sweep(uint64_t now, std::vector<std::pair<std::string, std::string>>* expired);

    uint64_t NextToken();

private:
    bool Alive(const Entry& entry, uint64_t now) const;

    std::vector<std::pair<std::string, Entry>> table_;
    uint64_t token_seq_ = 1;
};

}  // namespace jsfs::control
