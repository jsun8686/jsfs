#pragma once

#include <unistd.h>

#include <cstdint>
#include <memory>

#include "allocator.h"
#include "meta_access.h"
#include "pool_registry.h"

namespace jsfs_test {

struct MetaEnv {
    std::unique_ptr<jsfs::pool::IPoolBackend> backend;
    std::unique_ptr<jsfs::meta::MetaAllocator> allocator;
    std::unique_ptr<jsfs::meta::MetaStore> store;
};

inline uint64_t NextFsid()
{
    static uint64_t counter = 0;
    return (static_cast<uint64_t>(::getpid()) << 24) | (0x990000ull + (++counter));
}

inline MetaEnv MakeMetaEnv(uint64_t fsid, uint32_t rank, uint64_t dram = 64ull * 1024 * 1024)
{
    MetaEnv env;
    env.backend = jsfs::pool::CreatePoolBackend("posix_shm");
    jsfs::pool::PoolConfig config;
    config.fsid = fsid;
    config.world_size = 4;
    config.rank_id = rank;
    config.max_dram_size = dram;
    config.max_hbm_size = 0;
    jsfs::Status s = env.backend->Join(config);
    if (s.IsError()) {
        return env;
    }
    env.allocator = std::make_unique<jsfs::meta::MetaAllocator>(env.backend.get());
    s = env.allocator->Init();
    if (s.IsError()) {
        return env;
    }
    env.store = std::make_unique<jsfs::meta::MetaStore>(env.backend.get(), fsid);
    s = env.store->Init(env.allocator.get(), 4);
    if (s.IsError()) {
        env.store.reset();
        return env;
    }
    return env;
}

}  // namespace jsfs_test
