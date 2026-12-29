#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "kv_lease.h"
#include "status.h"

namespace jsfs::control {

class StoreService {
public:
    StoreService();
    ~StoreService();

    Status Start(const std::string& host, uint16_t port);
    void Stop();

    uint16_t port() const;

private:
    void AcceptLoop();
    void ServeConnection(int fd);
    void SweepLoop();
    void NotifyWatchers(const std::string& key, const std::string& value);

    KvLease kv_;
    std::mutex mutex_;
    int listen_fd_ = -1;
    uint16_t port_ = 0;
    std::thread accept_thread_;
    std::thread sweep_thread_;
    std::atomic<bool> running_{false};

    struct Watcher {
        int fd;
        std::string prefix;
    };
    std::vector<Watcher> watchers_;
    std::mutex write_mutex_;
    std::mutex conn_mutex_;
    std::vector<int> conns_;
};

}  // namespace jsfs::control
