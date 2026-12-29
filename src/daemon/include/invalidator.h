#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "status.h"
#include "store_client.h"

struct fuse_session;

namespace jsfs::daemon {

class Invalidator {
public:
    Invalidator();
    ~Invalidator();

    Invalidator(const Invalidator&) = delete;
    Invalidator& operator=(const Invalidator&) = delete;

    Status Start(struct fuse_session* session, uint64_t fsid, const std::string& host,
                 uint16_t port);
    void Stop();

    void EnqueueInval(uint64_t ino_value);
    bool Enabled() const;

    control::StoreClient* store() const;

private:
    void OnEvent(const std::string& key, const std::string& value);
    void PublishLoop();

    struct fuse_session* session_ = nullptr;
    uint64_t fsid_ = 0;
    std::string inval_prefix_;
    std::unique_ptr<control::StoreClient> store_;

    std::mutex queue_mutex_;
    std::condition_variable queue_cv_;
    std::vector<uint64_t> pending_;
    std::thread publish_thread_;
    std::atomic<bool> running_{false};
};

}  // namespace jsfs::daemon
