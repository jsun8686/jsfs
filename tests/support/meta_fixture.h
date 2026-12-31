#pragma once

#include <unistd.h>

#include <cstdint>
#include <map>
#include <memory>

#include "allocator.h"
#include "meta_access.h"
#include "pool_env.h"
#include "pool_registry.h"

namespace jsfs_test {

struct MetaEnv {
    std::shared_ptr<PoolHost> host;
    std::unique_ptr<jsfs::pool::IPoolBackend> backend;
    std::unique_ptr<jsfs::meta::MetaAllocator> allocator;
    std::unique_ptr<jsfs::meta::MetaStore> store;
};

inline uint64_t NextFsid()
{
    static uint64_t counter = 0;
    return (static_cast<uint64_t>(::getpid()) << 24) | (0x990000ull + (++counter));
}

inline std::shared_ptr<PoolHost>& SharedPoolHost(uint64_t fsid)
{
    static std::map<uint64_t, std::shared_ptr<PoolHost>> hosts;
    return hosts[fsid];
}

inline MetaEnv MakeMetaEnv(uint64_t fsid, uint32_t rank, uint64_t dram = 64ull * 1024 * 1024)
{
    MetaEnv env;
    std::shared_ptr<PoolHost>& host = SharedPoolHost(fsid);
    if (host == nullptr) {
        host = std::make_shared<PoolHost>();
        if (!host->Start(fsid, 4, dram, 0)) {
            host.reset();
            return env;
        }
    }
    env.host = host;
    jsfs::pool::PooldClient* client = env.host->first();
    if (rank != 0) {
        client = env.host->JoinRank(fsid, 4, dram, 0, rank);
        if (client == nullptr) {
            env.host.reset();
            return env;
        }
    }
    env.backend = jsfs::pool::CreatePoolBackend("simu");
    jsfs::Status s = env.backend->Join(env.host->Config(fsid, client));
    if (s.IsError()) {
        return env;
    }
    env.allocator = std::make_unique<jsfs::meta::MetaAllocator>(env.backend.get());
    s = env.allocator->Init();
    if (s.IsError()) {
        return env;
    }
    env.store = std::make_unique<jsfs::meta::MetaStore>(env.backend.get(), fsid);
    s = env.store->Init(env.allocator.get());
    if (s.IsError()) {
        env.store.reset();
        return env;
    }
    return env;
}

}  // namespace jsfs_test
