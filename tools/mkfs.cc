#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unistd.h>

#include "allocator.h"
#include "layout.h"
#include "meta_access.h"
#include "pool_registry.h"
#include "poold_client.h"
#include "store_client.h"
#include "superblock.h"

namespace {

bool ParseUint64(const char* text, uint64_t* out)
{
    char* end = nullptr;
    const unsigned long long value = std::strtoull(text, &end, 0);
    if (end == nullptr || *end != '\0') {
        return false;
    }
    *out = value;
    return true;
}

bool ParseStoreAddr(const char* text, std::string* host, uint16_t* port)
{
    const char* colon = std::strchr(text, ':');
    if (colon == nullptr || colon == text) {
        return false;
    }
    char* end = nullptr;
    const unsigned long value = std::strtoul(colon + 1, &end, 10);
    if (end == nullptr || *end != '\0' || value == 0 || value > 0xFFFF) {
        return false;
    }
    host->assign(text, static_cast<size_t>(colon - text));
    *port = static_cast<uint16_t>(value);
    return true;
}

}  // namespace

int main(int argc, char** argv)
{
    uint64_t fsid = 0;
    uint64_t world = 1;
    uint64_t dram = 512ull * 1024 * 1024;
    uint64_t hbm = 0;
    const char* data_dir = "/dev/shm";
    const char* backend_name = "posix_shm";
    const char* store_addr = nullptr;
    const char* poold_addr = nullptr;
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::strcmp(argv[i], "--fsid") == 0) {
            if (!ParseUint64(argv[i + 1], &fsid)) {
                return 2;
            }
        } else if (std::strcmp(argv[i], "--world") == 0) {
            if (!ParseUint64(argv[i + 1], &world)) {
                return 2;
            }
        } else if (std::strcmp(argv[i], "--dram") == 0) {
            if (!ParseUint64(argv[i + 1], &dram)) {
                return 2;
            }
        } else if (std::strcmp(argv[i], "--hbm") == 0) {
            if (!ParseUint64(argv[i + 1], &hbm)) {
                return 2;
            }
        } else if (std::strcmp(argv[i], "--dir") == 0) {
            data_dir = argv[i + 1];
        } else if (std::strcmp(argv[i], "--backend") == 0) {
            backend_name = argv[i + 1];
        } else if (std::strcmp(argv[i], "--store") == 0) {
            store_addr = argv[i + 1];
        } else if (std::strcmp(argv[i], "--poold") == 0) {
            poold_addr = argv[i + 1];
        }
    }
    if (fsid == 0 || store_addr == nullptr || poold_addr == nullptr) {
        std::fprintf(stderr,
                     "usage: mkfs --fsid <id> --store host:port --poold host:port "
                     "[--world N] [--dram bytes] [--hbm bytes] [--dir path] "
                     "[--backend name]\n");
        return 2;
    }
    std::string store_host;
    uint16_t store_port = 0;
    if (!ParseStoreAddr(store_addr, &store_host, &store_port)) {
        std::fprintf(stderr, "mkfs: invalid store address: %s\n", store_addr);
        return 2;
    }
    std::string poold_host;
    uint16_t poold_port = 0;
    if (!ParseStoreAddr(poold_addr, &poold_host, &poold_port)) {
        std::fprintf(stderr, "mkfs: invalid poold address: %s\n", poold_addr);
        return 2;
    }

    jsfs::pool::PooldClient poold;
    jsfs::Status s = poold.Connect(poold_host, poold_port);
    if (s.IsError()) {
        std::fprintf(stderr, "mkfs: poold connect failed: %s\n", s.message().c_str());
        return 1;
    }
    s = poold.Create(fsid, static_cast<uint32_t>(world), dram, hbm);
    if (s.IsError() && s.code() != jsfs::Code::Eexists) {
        std::fprintf(stderr, "mkfs: pool create failed: %s\n", s.message().c_str());
        return 1;
    }
    s = poold.Join(fsid, 0xFFFFFFFFu, 30000);
    if (s.IsError()) {
        std::fprintf(stderr, "mkfs: pool join failed: %s\n", s.message().c_str());
        return 1;
    }

    auto backend = jsfs::pool::CreatePoolBackend(backend_name);
    if (backend == nullptr) {
        std::fprintf(stderr, "mkfs: pool backend unavailable\n");
        return 1;
    }
    char pool_path[256];
    std::snprintf(pool_path, sizeof(pool_path), "%s/jsfs_pool_%016llx", data_dir,
                  static_cast<unsigned long long>(fsid));
    ::unlink(pool_path);
    char shm_path[256];
    std::snprintf(shm_path, sizeof(shm_path), "%s/jsfs_shm_%016llx", data_dir,
                  static_cast<unsigned long long>(fsid));
    ::unlink(shm_path);
    char locator_path[256];
    std::snprintf(locator_path, sizeof(locator_path), "%s/jsfs_loc_%016llx", data_dir,
                  static_cast<unsigned long long>(fsid));
    ::unlink(locator_path);
    jsfs::pool::PoolConfig config;
    config.fsid = fsid;
    config.world_size = poold.world();
    config.rank_id = poold.rank();
    config.max_dram_size = poold.max_dram();
    config.max_hbm_size = poold.max_hbm();
    config.data_dir = data_dir;
    config.poold = &poold;
    s = backend->Join(config);
    if (s.IsError()) {
        std::fprintf(stderr, "mkfs: join failed: %s\n", s.message().c_str());
        return 1;
    }

    jsfs::pool::GvaInfo super_slice;
    s = backend->Allocate(2ull * 1024 * 1024, jsfs::pool::Media::HOST, &super_slice);
    if (s.IsError()) {
        std::fprintf(stderr, "mkfs: superblock slice failed: %s\n", s.message().c_str());
        return 1;
    }

    jsfs::meta::MetaAllocator allocator(backend.get());
    s = allocator.Init();
    if (s.IsError()) {
        std::fprintf(stderr, "mkfs: allocator init failed\n");
        return 1;
    }
    jsfs::meta::MetaStore store(backend.get(), fsid);
    s = store.Init(&allocator, 4);
    if (s.IsError()) {
        std::fprintf(stderr, "mkfs: metastore init failed: %s\n", s.message().c_str());
        return 1;
    }

    jsfs::Gva root;
    s = store.CreateBlock(jsfs::meta::kRecordDir, jsfs::Gva(), 0755, 0, 0, &root);
    if (s.IsError()) {
        std::fprintf(stderr, "mkfs: root create failed: %s\n", s.message().c_str());
        return 1;
    }
    {
        jsfs::meta::MetaBuf buf;
        jsfs::meta::MetaBlockView view(buf.data);
        if (store.ReadBlock(root, buf.data).IsError()) {
            std::fprintf(stderr, "mkfs: root read failed\n");
            return 1;
        }
        view.set_nlink(2);
        view.RecomputeCrc();
        if (store.WriteBlock(root, buf.data).IsError()) {
            std::fprintf(stderr, "mkfs: root write failed\n");
            return 1;
        }
    }

    jsfs::meta::SuperblockData data;
    data.fsid = fsid;
    data.cluster_uuid = fsid;
    data.root_inode_gva = root;
    data.root_gen = 1;
    data.chunk_size = static_cast<uint32_t>(jsfs::meta::kChunkSize);
    data.slab_default = static_cast<uint32_t>(jsfs::meta::MetaAllocator::kSliceSize);
    data.max_dram_size = dram;
    data.max_hbm_size = hbm;
    data.world_size = static_cast<uint32_t>(world);
    data.data_op_type = 0;
    data.features = 0;
    data.ro_compat = 0;
    jsfs::meta::SuperblockLocation loc{super_slice.gva, super_slice.gva + 0x1000};
    jsfs::meta::SuperblockData committed;
    s = jsfs::meta::SuperblockFormat(store, data, loc, &committed);
    if (s.IsError()) {
        std::fprintf(stderr, "mkfs: superblock format failed: %s\n", s.message().c_str());
        return 1;
    }
    s = jsfs::meta::SuperblockCommit(store, loc, &committed);
    if (s.IsError()) {
        std::fprintf(stderr, "mkfs: superblock commit failed: %s\n", s.message().c_str());
        return 1;
    }

    jsfs::meta::SuperblockData loaded;
    s = jsfs::meta::SuperblockLoad(store, loc, &loaded);
    if (s.IsError() || loaded.root_inode_gva != root) {
        std::fprintf(stderr, "mkfs: superblock verify failed\n");
        return 1;
    }

    std::printf("fsid=%llu super_a=0x%llx root=0x%llx root_gen=%llu\n",
                static_cast<unsigned long long>(fsid),
                static_cast<unsigned long long>(loc.record_a.Value()),
                static_cast<unsigned long long>(root.Value()),
                static_cast<unsigned long long>(loaded.root_gen));

    {
        jsfs::control::StoreClient store_client;
        jsfs::Status store_status = store_client.Connect(store_host, store_port);
        if (store_status.IsError()) {
            std::fprintf(stderr, "mkfs: store connect failed: %s\n",
                         store_status.message().c_str());
            return 1;
        }
        char pool_key[48];
        std::snprintf(pool_key, sizeof(pool_key), "pool:%016llx",
                      static_cast<unsigned long long>(fsid));
        char pool_value[380];
        std::snprintf(pool_value, sizeof(pool_value), "%s|%llx|%s|%s", data_dir,
                      static_cast<unsigned long long>(loc.record_a.Value()), backend_name,
                      poold_addr);
        store_status = store_client.Set(pool_key, pool_value);
        if (store_status.IsError()) {
            std::fprintf(stderr, "mkfs: store register failed: %s\n",
                         store_status.message().c_str());
            return 1;
        }
        store_client.Close();
    }

    backend->Shutdown();
    poold.Leave();
    poold.Close();
    return 0;
}
