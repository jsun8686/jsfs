#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "allocator.h"
#include "dir_tree.h"
#include "extent_tree.h"
#include "gva.h"
#include "meta_access.h"
#include "pool_backend.h"
#include "poold_client.h"
#include "status.h"
#include "store_client.h"
#include "stream_mgr.h"
#include "superblock.h"

namespace jsfs::client {

struct SessionConfig {
    uint64_t fsid = 0;
    uint32_t flags = 0;
    uint64_t prefetch_bytes = 0;
    void* stream = nullptr;
    std::string store_host;
    uint16_t store_port = 0;
};

class Session {
public:
    Session();
    ~Session();

    static Status Create(const SessionConfig& config, std::unique_ptr<Session>* out);

    Status Init(const SessionConfig& config);

    pool::IPoolBackend* backend() const;
    meta::MetaAllocator* allocator() const;
    meta::MetaStore* store() const;
    meta::DirTree* dir_tree() const;
    meta::ExtentTree* extent_tree() const;
    uint64_t fsid() const;
    Gva root_gva() const;
    const std::string& data_dir() const;
    StreamMgr* streams();

    control::StoreClient* control_store() const;
    pool::PooldClient* poold() const;
    std::string InvalKey(uint64_t ino_value) const;

    Status AllocDeviceBuffer(uint64_t size, uint64_t* dva);
    bool DeviceBufferValid(uint64_t dva, uint64_t size) const;
    Gva arena_base() const;
    uint64_t arena_size() const;
    uint64_t arena_used() const;

private:
    Status EnsureArena();
    Status BindControlStore();
    Status LoadRoot();

    SessionConfig config_;
    std::string backend_name_;
    std::string data_dir_;
    uint64_t super_record_a_ = 0;
    std::string poold_host_;
    uint16_t poold_port_ = 0;
    std::unique_ptr<pool::PooldClient> poold_;
    std::unique_ptr<pool::IPoolBackend> backend_;
    std::unique_ptr<meta::MetaAllocator> allocator_;
    std::unique_ptr<meta::MetaStore> store_;
    std::unique_ptr<meta::DirTree> dir_tree_;
    std::unique_ptr<meta::ExtentTree> extent_tree_;
    std::unique_ptr<control::StoreClient> control_store_;
    StreamMgr streams_;
    Gva root_gva_;
    Gva arena_base_;
    uint64_t arena_size_ = 0;
    uint64_t arena_used_ = 0;
    bool arena_failed_ = false;
};

}  // namespace jsfs::client
