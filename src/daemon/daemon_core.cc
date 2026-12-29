#include "daemon_core.h"

#include <cstdio>
#include <cstring>

#include <sys/stat.h>

#include "data_host.h"
#include "inode_cache.h"

namespace jsfs::daemon {

Status LocatorPath(const DaemonConfig& config, std::string* out)
{
    if (config.fsid == 0) {
        return Status::Error(Code::Einval, "fsid is required");
    }
    char name[80];
    std::snprintf(name, sizeof(name), "jsfs_loc_%016llx",
                  static_cast<unsigned long long>(config.fsid));
    *out = config.data_dir + "/" + name;
    return Status::Ok();
}

Status DaemonCore::Create(const DaemonConfig& config, std::unique_ptr<DaemonCore>* out)
{
    std::unique_ptr<DaemonCore> core(new DaemonCore());
    Status s = core->Init(config);
    if (s.IsError()) {
        return s;
    }
    *out = std::move(core);
    return Status::Ok();
}

DaemonCore::~DaemonCore() = default;

void DaemonCore::set_data_notifier(std::function<void(uint64_t)> notifier)
{
    data_notifier_ = std::move(notifier);
}

void DaemonCore::NotifyDataChanged(uint64_t ino_value)
{
    if (data_notifier_ != nullptr) {
        data_notifier_(ino_value);
    }
}

void DaemonCore::set_control_store(control::StoreClient* store)
{
    control_store_ = store;
}

control::StoreClient* DaemonCore::control_store() const
{
    return control_store_;
}

uint64_t DaemonCore::fsid() const
{
    return config_.fsid;
}

Status DaemonCore::Init(const DaemonConfig& config)
{
    config_ = config;
    backend_ = pool::CreatePoolBackend(config.backend_name);
    if (backend_ == nullptr) {
        return Status::Error(Code::Enodev, "pool backend unavailable: " + config.backend_name);
    }
    pool::PoolConfig pool_config;
    pool_config.fsid = config.fsid;
    pool_config.world_size = config.world_size;
    pool_config.rank_id = config.rank_id;
    pool_config.max_dram_size = config.max_dram_size;
    pool_config.max_hbm_size = config.max_hbm_size;
    pool_config.data_dir = config.data_dir;
    Status s = backend_->Join(pool_config);
    if (s.IsError()) {
        return s;
    }

    allocator_ = std::make_unique<meta::MetaAllocator>(backend_.get());
    s = allocator_->Init();
    if (s.IsError()) {
        return s;
    }
    store_ = std::make_unique<meta::MetaStore>(backend_.get(), config.fsid);
    s = store_->Init(allocator_.get(), 4);
    if (s.IsError()) {
        return s;
    }

    unsigned long long super_a = 0;
    if (config_.super_record_a != 0) {
        super_a = config_.super_record_a;
    } else {
        std::string locator;
        s = LocatorPath(config_, &locator);
        if (s.IsError()) {
            return s;
        }
        FILE* fp = std::fopen(locator.c_str(), "r");
        if (fp == nullptr) {
            return Status::Error(Code::Enoent, "superblock locator missing: " + locator);
        }
        const int parsed = std::fscanf(fp, "%llx", &super_a);
        std::fclose(fp);
        if (parsed != 1) {
            return Status::Error(Code::Eio, "superblock locator invalid");
        }
    }
    const meta::SuperblockLocation loc{Gva::From(super_a), Gva::From(super_a + 0x1000)};
    s = meta::SuperblockLoad(*store_, loc, &super_);
    if (s.IsError()) {
        return s;
    }
    if (super_.fsid != config.fsid) {
        return Status::Error(Code::Einval, "superblock fsid mismatch");
    }
    root_ = super_.root_inode_gva;

    dir_tree_ = std::make_unique<meta::DirTree>(store_.get(), allocator_.get());
    extent_tree_ = std::make_unique<meta::ExtentTree>(store_.get(), allocator_.get());

    InodeCache::Options cache_opts;
    cache_opts.ttl_ms = config.ttl_ms;
    cache_opts.negative_ttl_ms = config.negative_ttl_ms;
    cache_opts.strict = config.strict;
    cache_ = std::make_unique<InodeCache>(store_.get(), backend_.get(), dir_tree_.get(), cache_opts);

    data_ = std::make_unique<DataHost>(store_.get(), allocator_.get(), extent_tree_.get(),
                                       backend_.get());
    s = data_->Init();
    if (s.IsError()) {
        return s;
    }
    return Status::Ok();
}

Gva DaemonCore::ResolveIno(uint64_t ino) const
{
    if (ino == 1) {
        return root_;
    }
    return Gva::From(ino);
}

uint64_t DaemonCore::ToKernelIno(Gva gva) const
{
    if (gva == root_) {
        return 1;
    }
    return gva.Value();
}

uint64_t DaemonCore::RootIno() const
{
    return root_.Value();
}

meta::MetaStore* DaemonCore::store()
{
    return store_.get();
}

meta::MetaAllocator* DaemonCore::allocator()
{
    return allocator_.get();
}

meta::DirTree* DaemonCore::dir_tree()
{
    return dir_tree_.get();
}

meta::ExtentTree* DaemonCore::extent_tree()
{
    return extent_tree_.get();
}

pool::IPoolBackend* DaemonCore::backend()
{
    return backend_.get();
}

InodeCache* DaemonCore::cache()
{
    return cache_.get();
}

DataHost* DaemonCore::data()
{
    return data_.get();
}

const meta::SuperblockData& DaemonCore::super() const
{
    return super_;
}

uint64_t DaemonCore::DataQuarantineMs() const
{
    return config_.data_quarantine_ms;
}

double DaemonCore::TimeoutSec() const
{
    return static_cast<double>(config_.ttl_ms) / 1000.0;
}

double DaemonCore::NegativeTimeoutSec() const
{
    return static_cast<double>(config_.negative_ttl_ms) / 1000.0;
}

}  // namespace jsfs::daemon
