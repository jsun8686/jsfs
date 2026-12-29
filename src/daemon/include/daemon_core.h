#pragma once

#include <functional>
#include <memory>
#include <string>

#include "allocator.h"
#include "dir_tree.h"
#include "extent_tree.h"
#include "meta_access.h"
#include "pool_registry.h"
#include "status.h"
#include "store_client.h"
#include "superblock.h"

namespace jsfs::daemon {

class InodeCache;
class DataHost;

struct DaemonConfig {
    uint64_t fsid = 0;
    uint32_t world_size = 4;
    uint32_t rank_id = 0;
    uint64_t max_dram_size = 512ull * 1024 * 1024;
    uint64_t max_hbm_size = 0;
    std::string backend_name = "mf";
    std::string data_dir = "/dev/shm";
    uint64_t super_record_a = 0;
    uint64_t ttl_ms = 1000;
    uint64_t negative_ttl_ms = 250;
    bool strict = false;
    uint64_t data_quarantine_ms = 5000;
};

class DaemonCore {
public:
    static Status Create(const DaemonConfig& config, std::unique_ptr<DaemonCore>* out);
    ~DaemonCore();

    DaemonCore(const DaemonCore&) = delete;
    DaemonCore& operator=(const DaemonCore&) = delete;

    Gva ResolveIno(uint64_t ino) const;
    uint64_t ToKernelIno(Gva gva) const;
    uint64_t RootIno() const;

    meta::MetaStore* store();
    meta::MetaAllocator* allocator();
    meta::DirTree* dir_tree();
    meta::ExtentTree* extent_tree();
    pool::IPoolBackend* backend();
    InodeCache* cache();
    DataHost* data();
    const meta::SuperblockData& super() const;

    uint64_t DataQuarantineMs() const;
    double TimeoutSec() const;
    double NegativeTimeoutSec() const;

    void set_data_notifier(std::function<void(uint64_t)> notifier);
    void NotifyDataChanged(uint64_t ino_value);

    void set_control_store(control::StoreClient* store);
    control::StoreClient* control_store() const;
    uint64_t fsid() const;

private:
    DaemonCore() = default;
    Status Init(const DaemonConfig& config);

    DaemonConfig config_;
    std::unique_ptr<pool::IPoolBackend> backend_;
    std::unique_ptr<meta::MetaAllocator> allocator_;
    std::unique_ptr<meta::MetaStore> store_;
    std::unique_ptr<meta::DirTree> dir_tree_;
    std::unique_ptr<meta::ExtentTree> extent_tree_;
    std::unique_ptr<InodeCache> cache_;
    std::unique_ptr<DataHost> data_;
    meta::SuperblockData super_;
    Gva root_;
    std::function<void(uint64_t)> data_notifier_;
    control::StoreClient* control_store_ = nullptr;
};

Status LocatorPath(const DaemonConfig& config, std::string* out);

}  // namespace jsfs::daemon
