#include "invalidator.h"

#include <fuse_lowlevel.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>

namespace jsfs::daemon {

namespace {

constexpr uint64_t kPublishDebounceMs = 50;

bool ParseInvalKey(const std::string& key, const std::string& prefix, uint64_t* ino_value)
{
    if (key.compare(0, prefix.size(), prefix) != 0) {
        return false;
    }
    const std::string tail = key.substr(prefix.size());
    if (tail.empty()) {
        return false;
    }
    char* end = nullptr;
    const unsigned long long value = std::strtoull(tail.c_str(), &end, 10);
    if (end == nullptr || *end != '\0' || value == 0) {
        return false;
    }
    *ino_value = value;
    return true;
}

}  // namespace

Invalidator::Invalidator() = default;

Invalidator::~Invalidator()
{
    Stop();
}

bool Invalidator::Enabled() const
{
    return store_ != nullptr;
}

control::StoreClient* Invalidator::store() const
{
    return store_.get();
}

Status Invalidator::Start(struct fuse_session* session, uint64_t fsid, const std::string& host,
                          uint16_t port)
{
    session_ = session;
    fsid_ = fsid;
    char prefix[40];
    std::snprintf(prefix, sizeof(prefix), "inval:%016llx:",
                  static_cast<unsigned long long>(fsid));
    inval_prefix_ = prefix;

    store_ = std::make_unique<control::StoreClient>();
    Status s = store_->Connect(host, port);
    if (s.IsError()) {
        store_.reset();
        return s;
    }
    s = store_->Watch(inval_prefix_,
                      [this](const std::string& key, const std::string& value) {
                          OnEvent(key, value);
                      });
    if (s.IsError()) {
        store_->Close();
        store_.reset();
        return s;
    }

    running_.store(true);
    publish_thread_ = std::thread([this] { PublishLoop(); });
    return Status::Ok();
}

void Invalidator::Stop()
{
    if (running_.exchange(false)) {
        queue_cv_.notify_all();
        if (publish_thread_.joinable()) {
            publish_thread_.join();
        }
    }
    if (store_ != nullptr) {
        store_->Close();
        store_.reset();
    }
}

void Invalidator::EnqueueInval(uint64_t ino_value)
{
    if (!running_.load()) {
        return;
    }
    {
        std::lock_guard<std::mutex> guard(queue_mutex_);
        for (const uint64_t ino : pending_) {
            if (ino == ino_value) {
                return;
            }
        }
        pending_.push_back(ino_value);
    }
    queue_cv_.notify_all();
}

void Invalidator::PublishLoop()
{
    std::vector<uint64_t> batch;
    while (running_.load()) {
        {
            std::unique_lock<std::mutex> lock(queue_mutex_);
            queue_cv_.wait_for(lock, std::chrono::milliseconds(kPublishDebounceMs),
                               [this] { return !pending_.empty() || !running_.load(); });
            if (!running_.load()) {
                break;
            }
            batch.swap(pending_);
        }
        for (const uint64_t ino_value : batch) {
            char key[80];
            std::snprintf(key, sizeof(key), "%s%llu", inval_prefix_.c_str(),
                          static_cast<unsigned long long>(ino_value));
            (void)store_->Set(key, std::string());
        }
        batch.clear();
    }
}

void Invalidator::OnEvent(const std::string& key, const std::string& value)
{
    (void)value;
    uint64_t ino_value = 0;
    if (!ParseInvalKey(key, inval_prefix_, &ino_value)) {
        return;
    }
    if (session_ == nullptr) {
        return;
    }
    (void)fuse_lowlevel_notify_inval_inode(session_, static_cast<fuse_ino_t>(ino_value), 0, 0);
}

}  // namespace jsfs::daemon
