#include "invalidator.h"

#include <fuse_lowlevel.h>

#include <cstdio>
#include <cstdlib>

namespace jsfs::daemon {

namespace {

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

Status Invalidator::Start(struct fuse_session* session, uint64_t fsid, const std::string& host,
                          uint16_t port, int32_t mesh_port)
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

    if (mesh_port >= 0) {
        s = mesh_.Start(static_cast<uint16_t>(mesh_port));
        if (s.IsError()) {
            store_->Close();
            store_.reset();
            return s;
        }
        mesh_running_ = true;
        s = mesh_.Subscribe(inval_prefix_,
                            [this](const std::string& key, const std::string& value) {
                                OnEvent(key, value);
                            });
        if (s.IsError()) {
            mesh_.Stop();
            mesh_running_ = false;
            store_->Close();
            store_.reset();
            return s;
        }
    }
    return Status::Ok();
}

void Invalidator::Stop()
{
    if (store_ != nullptr) {
        store_->Close();
        store_.reset();
    }
    if (mesh_running_) {
        mesh_.Stop();
        mesh_running_ = false;
    }
}

void Invalidator::Publish(uint64_t ino_value)
{
    if (mesh_running_) {
        char key[80];
        std::snprintf(key, sizeof(key), "%s%llu", inval_prefix_.c_str(),
                      static_cast<unsigned long long>(ino_value));
        (void)mesh_.Publish(key, std::string());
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
