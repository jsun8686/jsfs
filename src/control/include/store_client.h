#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "control_store.h"

namespace jsfs::control {

class StoreClient : public IControlStore {
public:
    StoreClient();
    ~StoreClient() override;

    Status Connect(const std::string& host, uint16_t port, uint64_t timeout_ms = 2000);
    void Close();

    Status Ping();
    Status Get(const std::string& key, std::string* value) override;
    Status Set(const std::string& key, const std::string& value) override;
    Status Cas(const std::string& key, const std::string& expect,
               const std::string& value) override;
    Status Lease(const std::string& key, uint32_t ttl_ms, uint64_t* token) override;
    Status Lease(const std::string& key, uint32_t ttl_ms, const std::string& value,
                 uint64_t* token);
    Status Renew(const std::string& key, uint64_t token, uint32_t ttl_ms) override;
    Status Watch(const std::string& prefix, WatchCb cb) override;
    Status Unwatch(const std::string& prefix);
    Status Release(const std::string& key, uint64_t token);
    Status Scan(const std::string& prefix, std::vector<std::pair<std::string, std::string>>* out);

    void set_rpc_timeout_ms(uint64_t timeout_ms);

private:
    struct Pending {
        std::mutex mutex;
        std::condition_variable cv;
        bool done = false;
        uint16_t opcode = 0;
        std::vector<uint8_t> payload;
    };

    struct WatchEntry {
        std::string prefix;
        WatchCb cb;
    };

    void ReaderLoop();
    Status Call(uint16_t opcode, const std::vector<uint8_t>& payload, uint64_t timeout_ms,
                uint16_t* resp_opcode, std::vector<uint8_t>* resp_payload);
    Status SendRequest(uint16_t opcode, const std::vector<uint8_t>& payload, uint32_t request_id);

    int fd_ = -1;
    std::atomic<bool> running_{false};
    std::thread reader_thread_;
    std::mutex write_mutex_;
    std::mutex pending_mutex_;
    std::map<uint32_t, Pending*> pending_;
    uint32_t next_request_id_ = 1;
    uint64_t rpc_timeout_ms_ = 2000;
    std::mutex watch_mutex_;
    std::vector<WatchEntry> watches_;
};

}  // namespace jsfs::control
