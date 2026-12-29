#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include "mesh.h"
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
                 uint16_t port, int32_t mesh_port);
    void Stop();

    void Publish(uint64_t ino_value);
    bool Enabled() const;

private:
    void OnEvent(const std::string& key, const std::string& value);

    struct fuse_session* session_ = nullptr;
    uint64_t fsid_ = 0;
    std::string inval_prefix_;
    std::unique_ptr<control::StoreClient> store_;
    control::MeshNode mesh_;
    bool mesh_running_ = false;
};

}  // namespace jsfs::daemon
