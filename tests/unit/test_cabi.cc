#include "jsfs_test.h"

#include <fcntl.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "allocator.h"
#include "cabi_internal.h"
#include "dir_tree.h"
#include "extent_tree.h"
#include "jsfs.h"
#include "layout.h"
#include "meta_access.h"
#include "pool_backend.h"
#include "pool_registry.h"
#include "pool_server.h"
#include "poold_client.h"
#include "session.h"
#include "store_client.h"
#include "store_service.h"
#include "superblock.h"

namespace {

using jsfs::Code;
using jsfs::Gva;
using jsfs::Status;
using jsfs::meta::DirEntryModel;
using jsfs::meta::ExtentModel;
using jsfs::meta::MetaAllocator;
using jsfs::meta::MetaBuf;
using jsfs::meta::MetaBlockView;
using jsfs::meta::MetaStore;
using jsfs::meta::SuperblockData;
using jsfs::meta::SuperblockLocation;

constexpr uint64_t k2M = 2ull * 1024 * 1024;
constexpr uint64_t kDram = 256ull * 1024 * 1024;
constexpr uint64_t kHbm = 256ull * 1024 * 1024;

struct Fixture {
    uint64_t fsid = 0;
    std::string store_addr;
    jsfs::control::StoreService control_store;
    jsfs::pool::PoolServer poold_server;
    std::unique_ptr<jsfs::pool::PooldClient> poold;
    std::unique_ptr<jsfs::pool::IPoolBackend> backend;
    std::unique_ptr<MetaAllocator> allocator;
    std::unique_ptr<MetaStore> store;
    std::unique_ptr<jsfs::meta::DirTree> dir_tree;
    std::unique_ptr<jsfs::meta::ExtentTree> extent_tree;
    Gva root;

    explicit Fixture(uint64_t id)
    {
        fsid = id;
        if (control_store.Start("127.0.0.1", 0).IsError()) {
            return;
        }
        char addr[32];
        std::snprintf(addr, sizeof(addr), "127.0.0.1:%u",
                      static_cast<unsigned>(control_store.port()));
        store_addr = addr;
        if (poold_server.Start("127.0.0.1", 0).IsError()) {
            return;
        }
        std::snprintf(addr, sizeof(addr), "127.0.0.1:%u",
                      static_cast<unsigned>(poold_server.port()));
        const std::string poold_addr = addr;

        poold = std::make_unique<jsfs::pool::PooldClient>();
        if (poold->Connect("127.0.0.1", poold_server.port()).IsError()) {
            return;
        }
        Status s = poold->Create(fsid, 4, kDram, kHbm);
        if (s.IsError() && s.code() != Code::Ebusy) {
            return;
        }
        if (poold->Join(fsid, 0, 60000).IsError()) {
            return;
        }

        backend = jsfs::pool::CreatePoolBackend("simu");
        jsfs::pool::PoolConfig config;
        config.fsid = fsid;
        config.world_size = poold->world();
        config.rank_id = poold->rank();
        config.max_dram_size = poold->max_dram();
        config.max_hbm_size = poold->max_hbm();
        config.poold = poold.get();
        if (backend->Join(config).IsError()) {
            return;
        }
        jsfs::pool::GvaInfo super_slice;
        if (backend->Allocate(k2M, jsfs::pool::Media::HOST, &super_slice).IsError()) {
            return;
        }
        allocator = std::make_unique<MetaAllocator>(backend.get());
        if (allocator->Init().IsError()) {
            return;
        }
        store = std::make_unique<MetaStore>(backend.get(), fsid);
        if (store->Init(allocator.get()).IsError()) {
            return;
        }
        if (store->CreateBlock(jsfs::meta::kRecordDir, Gva(), 0755, 0, 0, &root).IsError()) {
            return;
        }
        {
            MetaBuf buf;
            if (store->ReadBlock(root, buf.data).IsOk()) {
                MetaBlockView view(buf.data);
                view.set_nlink(2);
                view.RecomputeCrc();
                store->WriteBlock(root, buf.data);
            }
        }
        dir_tree = std::make_unique<jsfs::meta::DirTree>(store.get(), allocator.get());
        extent_tree = std::make_unique<jsfs::meta::ExtentTree>(store.get(), allocator.get());

        SuperblockData data;
        data.fsid = fsid;
        data.cluster_uuid = fsid;
        data.root_inode_gva = root;
        data.root_gen = 1;
        data.chunk_size = static_cast<uint32_t>(jsfs::meta::kChunkSize);
        data.slab_default = static_cast<uint32_t>(MetaAllocator::kSliceSize);
        data.max_dram_size = kDram;
        data.max_hbm_size = kHbm;
        data.world_size = 4;
        SuperblockLocation loc{super_slice.gva, super_slice.gva + 0x1000};
        SuperblockData committed;
        if (jsfs::meta::SuperblockFormat(*store, data, loc, &committed).IsError()) {
            return;
        }
        if (jsfs::meta::SuperblockCommit(*store, loc, &committed).IsError()) {
            return;
        }

        jsfs::control::StoreClient register_client;
        if (register_client.Connect("127.0.0.1", control_store.port()).IsError()) {
            return;
        }
        char pool_key[48];
        std::snprintf(pool_key, sizeof(pool_key), "pool:%016llx",
                      static_cast<unsigned long long>(fsid));
        char pool_value[380];
        std::snprintf(pool_value, sizeof(pool_value), "|%llx|simu|%s",
                      static_cast<unsigned long long>(loc.record_a.Value()),
                      poold_addr.c_str());
        if (register_client.Set(pool_key, pool_value).IsError()) {
            register_client.Close();
            return;
        }
        register_client.Close();
    }

    bool Ok() const
    {
        return store != nullptr;
    }

    Gva AuthorFile(const std::string& name, uint64_t offset, const void* data, uint64_t len)
    {
        Gva ino;
        if (store->CreateBlock(jsfs::meta::kRecordFile, root, 0644, 0, 0, &ino).IsError()) {
            return Gva();
        }
        DirEntryModel entry;
        entry.name = name;
        entry.child_gva = ino;
        entry.child_gen = 1;
        entry.type = jsfs::meta::kRecordFile;
        if (dir_tree->Insert(root, entry).IsError()) {
            return Gva();
        }
        if (len > 0) {
            const uint64_t end = offset + len;
            const uint64_t chunks = (end + jsfs::meta::kChunkSize - 1) / jsfs::meta::kChunkSize;
            jsfs::pool::GvaInfo info;
            if (allocator->AllocData(chunks * jsfs::meta::kChunkSize, &info).IsError()) {
                return Gva();
            }
            ExtentModel model;
            model.logical_start = 0;
            model.chunk_count = static_cast<uint32_t>(chunks);
            model.state = jsfs::meta::kExtentAllocated;
            model.data_gva = info.gva;
            model.owner_rank = info.owner_rank;
            model.valid_kind = jsfs::meta::kValidRange;
            model.physical_length = chunks * jsfs::meta::kChunkSize;
            model.block_generation = 1;
            model.valid_off = 0;
            model.valid_len = 0;
            if (extent_tree->AddExtent(ino, model).IsError()) {
                return Gva();
            }
            if (backend->WriteRange(info.gva, std::vector<uint8_t>(model.physical_length).data(),
                                    model.physical_length)
                    .IsError()) {
                return Gva();
            }
            std::vector<uint8_t> chunk(model.physical_length);
            std::memcpy(chunk.data() + offset, data, static_cast<size_t>(len));
            if (backend->WriteRange(info.gva, chunk.data(), model.physical_length).IsError()) {
                return Gva();
            }
            if (extent_tree->CommitValid(ino, end, 1).IsError()) {
                return Gva();
            }
        }
        return ino;
    }    bool AppendFile(Gva ino, uint64_t new_end, const void* data, uint64_t len)
    {
        std::vector<ExtentModel> plan;
        if (extent_tree->LoadPlan(ino, &plan).IsError()) {
            return false;
        }
        uint64_t covered = 0;
        for (const ExtentModel& model : plan) {
            if (model.state == jsfs::meta::kExtentFree ||
                model.state == jsfs::meta::kExtentDeleting) {
                continue;
            }
            covered = std::max(covered, model.logical_start + model.chunk_count);
        }
        const uint64_t chunks =
            (new_end + jsfs::meta::kChunkSize - 1) / jsfs::meta::kChunkSize;
        if (covered < chunks) {
            jsfs::pool::GvaInfo info;
            if (allocator->AllocData((chunks - covered) * jsfs::meta::kChunkSize, &info)
                    .IsError()) {
                return false;
            }
            ExtentModel model;
            model.logical_start = covered;
            model.chunk_count = static_cast<uint32_t>(chunks - covered);
            model.state = jsfs::meta::kExtentAllocated;
            model.data_gva = info.gva;
            model.owner_rank = info.owner_rank;
            model.valid_kind = jsfs::meta::kValidRange;
            model.physical_length = model.chunk_count * jsfs::meta::kChunkSize;
            model.block_generation = 1;
            model.valid_off = 0;
            model.valid_len = 0;
            if (extent_tree->AddExtent(ino, model).IsError()) {
                return false;
            }
            if (extent_tree->LoadPlan(ino, &plan).IsError()) {
                return false;
            }
        }
        const uint64_t write_begin = new_end - len;
        for (const ExtentModel& model : plan) {
            if (model.state == jsfs::meta::kExtentFree ||
                model.state == jsfs::meta::kExtentDeleting) {
                continue;
            }
            const uint64_t ext_start = model.logical_start * jsfs::meta::kChunkSize;
            const uint64_t ext_end = ext_start + model.physical_length;
            if (write_begin < ext_start || new_end > ext_end) {
                continue;
            }
            std::vector<uint8_t> chunk(static_cast<size_t>(len));
            std::memcpy(chunk.data(), data, static_cast<size_t>(len));
            if (backend->WriteRange(model.data_gva + (write_begin - ext_start), chunk.data(),
                                    len)
                    .IsError()) {
                return false;
            }
            return extent_tree->CommitValid(ino, new_end, 2).IsOk();
        }
        return false;
    }

    uint32_t SessionRefs(Gva ino)
    {
        MetaBuf buf;
        if (store->ReadBlock(ino, buf.data).IsError()) {
            return 0xFFFFFFFFu;
        }
        MetaBlockView view(buf.data);
        return view.session_refs();
    }

    void Cleanup()
    {
        char pool[64];
        std::snprintf(pool, sizeof(pool), "/dev/shm/jsfs_shm_%016llx",
                      static_cast<unsigned long long>(fsid));
        if (backend != nullptr) {
            backend->Shutdown();
        }
        if (poold != nullptr) {
            poold->Leave();
            poold->Close();
        }
        poold_server.Stop();
        control_store.Stop();
        ::unlink(pool);
        char locator[64];
        std::snprintf(locator, sizeof(locator), "/dev/shm/jsfs_loc_%016llx",
                      static_cast<unsigned long long>(fsid));
        ::unlink(locator);
        char mf[64];
        std::snprintf(mf, sizeof(mf), "/dev/shm/jsfs_pool_%016llx",
                      static_cast<unsigned long long>(fsid));
        ::unlink(mf);
    }
};

uint64_t NextFsid()
{
    static uint64_t counter = 0;
    return (static_cast<uint64_t>(::getpid()) << 32) | (++counter);
}

void MakeConfig(jsfs_config_t* cfg, uint64_t fsid, const std::string& store_addr)
{
    std::memset(cfg, 0, sizeof(*cfg));
    cfg->struct_size = sizeof(jsfs_config_t);
    cfg->abi_version = JSFS_ABI_VERSION;
    cfg->fsid = fsid;
    std::snprintf(cfg->store_url, sizeof(cfg->store_url), "%s", store_addr.c_str());
}

std::vector<uint8_t> Pattern(uint64_t size, uint8_t seed)
{
    std::vector<uint8_t> data(static_cast<size_t>(size));
    for (size_t i = 0; i < data.size(); ++i) {
        data[i] = static_cast<uint8_t>((i * 31 + seed) & 0xFF);
    }
    return data;
}

}  // namespace

JSFS_TEST(cabi_init_uninit)
{
    const uint64_t fsid = NextFsid();
    Fixture fixture(fsid);
    JSFS_CHECK(fixture.Ok());

    JSFS_CHECK_EQ(jsfs_init(nullptr), JSFS_EINVAL);
    jsfs_config_t cfg;
    MakeConfig(&cfg, fsid, fixture.store_addr);
    cfg.abi_version = JSFS_ABI_VERSION + 1;
    JSFS_CHECK_EQ(jsfs_init(&cfg), JSFS_EINVAL);
    MakeConfig(&cfg, fsid, fixture.store_addr);
    cfg.fsid = 0;
    JSFS_CHECK_EQ(jsfs_init(&cfg), JSFS_EINVAL);

    MakeConfig(&cfg, fsid, fixture.store_addr);
    JSFS_CHECK_EQ(jsfs_init(&cfg), JSFS_OK);
    JSFS_CHECK_EQ(jsfs_init(&cfg), JSFS_EBUSY);
    jsfs_uninit();
    jsfs_uninit();
    JSFS_CHECK_EQ(jsfs_init(&cfg), JSFS_OK);
    jsfs_uninit();

    fixture.Cleanup();
}

JSFS_TEST(cabi_open_close)
{
    const uint64_t fsid = NextFsid();
    Fixture fixture(fsid);
    JSFS_CHECK(fixture.Ok());
    Gva ino = fixture.AuthorFile("data.bin", 4096, "hello", 5);
    JSFS_CHECK(!ino.IsZero());

    jsfs_config_t cfg;
    MakeConfig(&cfg, fsid, fixture.store_addr);
    JSFS_CHECK_EQ(jsfs_init(&cfg), JSFS_OK);

    jsfs_file_t* file = nullptr;
    JSFS_CHECK_EQ(jsfs_open("/missing.bin", JSFS_OPEN_READ, nullptr, &file), JSFS_ENOENT);
    JSFS_CHECK_EQ(jsfs_open("/", JSFS_OPEN_READ, nullptr, &file), JSFS_ENOTDIR);
    JSFS_CHECK_EQ(jsfs_open("/data.bin", 0, nullptr, &file), JSFS_EINVAL);
    JSFS_CHECK_EQ(jsfs_open(nullptr, JSFS_OPEN_READ, nullptr, &file), JSFS_EINVAL);
    JSFS_CHECK_EQ(jsfs_open("/data.bin", JSFS_OPEN_READ, nullptr, nullptr), JSFS_EINVAL);

    JSFS_CHECK_EQ(jsfs_open("/data.bin", JSFS_OPEN_READ, nullptr, &file), JSFS_OK);
    JSFS_CHECK(file != nullptr);
    JSFS_CHECK_EQ(fixture.SessionRefs(ino), 1u);
    JSFS_CHECK_EQ(jsfs_close(file, 0), JSFS_OK);
    JSFS_CHECK_EQ(fixture.SessionRefs(ino), 0u);

    jsfs_uninit();
    fixture.Cleanup();
}

JSFS_TEST(cabi_read_flow)
{
    const uint64_t fsid = NextFsid();
    Fixture fixture(fsid);
    JSFS_CHECK(fixture.Ok());
    const uint64_t kOffset = 4096;
    const uint64_t kLen = 1ull * 1024 * 1024 + 12345;
    const std::vector<uint8_t> pattern = Pattern(kLen, 7);
    Gva ino = fixture.AuthorFile("big.bin", kOffset, pattern.data(), kLen);
    JSFS_CHECK(!ino.IsZero());

    jsfs_config_t cfg;
    MakeConfig(&cfg, fsid, fixture.store_addr);
    JSFS_CHECK_EQ(jsfs_init(&cfg), JSFS_OK);

    jsfs_file_t* file = nullptr;
    JSFS_CHECK_EQ(jsfs_open("/big.bin", JSFS_OPEN_READ, nullptr, &file), JSFS_OK);

    const uint64_t kRead = kOffset + kLen;
    std::vector<uint8_t> buffer(static_cast<size_t>(kRead), 0);
    JSFS_CHECK_EQ(jsfs_register_buffer(buffer.data(), kRead, JSFS_ADDR_HOST), JSFS_OK);

    jsfs_io_seg_t seg{};
    seg.file_offset = 0;
    seg.local_addr = reinterpret_cast<uint64_t>(buffer.data());
    seg.size = kRead;
    seg.is_write = 0;
    jsfs_io_batch_t batch{};
    batch.segs = &seg;
    batch.count = 1;
    batch.addr_type = JSFS_ADDR_HOST;
    JSFS_CHECK_EQ(jsfs_submit(file, &batch, nullptr), JSFS_OK);

    const uint8_t* bytes = buffer.data();
    bool hole_zero = true;
    for (uint64_t i = 0; i < kOffset; ++i) {
        if (bytes[i] != 0) {
            hole_zero = false;
        }
    }
    JSFS_CHECK(hole_zero);
    JSFS_CHECK(std::memcmp(bytes + kOffset, pattern.data(), static_cast<size_t>(kLen)) == 0);

    jsfs_io_seg_t bad{};
    bad.file_offset = kRead;
    bad.local_addr = reinterpret_cast<uint64_t>(buffer.data());
    bad.size = 16;
    bad.is_write = 0;
    batch.segs = &bad;
    JSFS_CHECK_EQ(jsfs_submit(file, &batch, nullptr), JSFS_EINVAL);

    bad.file_offset = 0;
    bad.local_addr = 0;
    bad.size = 16;
    JSFS_CHECK_EQ(jsfs_submit(file, &batch, nullptr), JSFS_EINVAL);

    bad.local_addr = reinterpret_cast<uint64_t>(buffer.data());
    bad.size = 0;
    JSFS_CHECK_EQ(jsfs_submit(file, &batch, nullptr), JSFS_EINVAL);

    JSFS_CHECK_EQ(jsfs_close(file, 0), JSFS_OK);
    jsfs_uninit();
    fixture.Cleanup();
}

JSFS_TEST(cabi_write_flow)
{
    const uint64_t fsid = NextFsid();
    Fixture fixture(fsid);
    JSFS_CHECK(fixture.Ok());
    Gva ino = fixture.AuthorFile("out.bin", 0, nullptr, 0);
    JSFS_CHECK(!ino.IsZero());

    jsfs_config_t cfg;
    MakeConfig(&cfg, fsid, fixture.store_addr);
    JSFS_CHECK_EQ(jsfs_init(&cfg), JSFS_OK);

    jsfs_file_t* file = nullptr;
    JSFS_CHECK_EQ(jsfs_open("/out.bin", JSFS_OPEN_READ | JSFS_OPEN_WRITE, nullptr, &file),
                  JSFS_OK);

    auto* session = jsfs::client::CabiSession();
    JSFS_CHECK(session != nullptr);
    const uint64_t kWindow = 2ull * 1024 * 1024;
    const uint64_t kWrite = 300000;
    const std::vector<uint8_t> pattern = Pattern(kWrite, 11);
    std::vector<uint8_t> buffer(static_cast<size_t>(kWindow), 0);
    std::memcpy(buffer.data(), pattern.data(), pattern.size());
    JSFS_CHECK_EQ(jsfs_register_buffer(buffer.data(), kWindow, JSFS_ADDR_HOST), JSFS_OK);

    jsfs_io_seg_t seg{};
    seg.file_offset = 0;
    seg.local_addr = reinterpret_cast<uint64_t>(buffer.data());
    seg.size = kWrite;
    seg.is_write = 1;
    jsfs_io_batch_t batch{};
    batch.segs = &seg;
    batch.count = 1;
    batch.addr_type = JSFS_ADDR_HOST;
    JSFS_CHECK_EQ(jsfs_submit(file, &batch, nullptr), JSFS_EPERM_WRITE);

    JSFS_CHECK_EQ(jsfs_prepare_write(file, 0, kWindow), JSFS_OK);
    seg.file_offset = kWindow;
    seg.size = 4096;
    JSFS_CHECK_EQ(jsfs_submit(file, &batch, nullptr), JSFS_EPERM_WRITE);

    seg.file_offset = 0;
    seg.size = kWrite;
    JSFS_CHECK_EQ(jsfs_submit(file, &batch, nullptr), JSFS_OK);
    JSFS_CHECK_EQ(jsfs_commit(file, 0), JSFS_OK);

    MetaBuf buf;
    JSFS_CHECK(fixture.store->ReadBlock(ino, buf.data).IsOk());
    MetaBlockView meta_view(buf.data);
    JSFS_CHECK_EQ(meta_view.size(), kWrite);

    std::vector<ExtentModel> plan;
    JSFS_CHECK(fixture.extent_tree->LoadPlan(ino, &plan).IsOk());
    bool found = false;
    for (const ExtentModel& model : plan) {
        if (model.valid_len == 0) {
            continue;
        }
        std::vector<uint8_t> read_back(static_cast<size_t>(model.valid_len));
        if (session->backend()
                ->ReadRange(model.data_gva + model.valid_off, read_back.data(), model.valid_len)
                .IsOk()) {
            if (std::memcmp(read_back.data(), pattern.data(),
                            static_cast<size_t>(std::min<uint64_t>(kWrite, model.valid_len))) ==
                0) {
                found = true;
            }
        }
    }
    JSFS_CHECK(found);

    JSFS_CHECK_EQ(jsfs_close(file, 0), JSFS_OK);
    jsfs_uninit();
    fixture.Cleanup();
}

JSFS_TEST(cabi_refresh_stale)
{
    const uint64_t fsid = NextFsid();
    Fixture fixture(fsid);
    JSFS_CHECK(fixture.Ok());
    const uint64_t kLen = 100000;
    const std::vector<uint8_t> pattern = Pattern(kLen, 3);
    Gva ino = fixture.AuthorFile("grow.bin", 0, pattern.data(), kLen);
    JSFS_CHECK(!ino.IsZero());

    jsfs_config_t cfg;
    MakeConfig(&cfg, fsid, fixture.store_addr);
    JSFS_CHECK_EQ(jsfs_init(&cfg), JSFS_OK);

    jsfs_file_t* file = nullptr;
    JSFS_CHECK_EQ(jsfs_open("/grow.bin", JSFS_OPEN_READ, nullptr, &file), JSFS_OK);

    const uint64_t kExtra = 50000;
    std::vector<uint8_t> buffer(static_cast<size_t>(k2M), 0);
    JSFS_CHECK_EQ(jsfs_register_buffer(buffer.data(), k2M, JSFS_ADDR_HOST), JSFS_OK);

    jsfs_io_seg_t seg{};
    seg.file_offset = 0;
    seg.local_addr = reinterpret_cast<uint64_t>(buffer.data());
    seg.size = kLen;
    jsfs_io_batch_t batch{};
    batch.segs = &seg;
    batch.count = 1;
    batch.addr_type = JSFS_ADDR_HOST;
    JSFS_CHECK_EQ(jsfs_submit(file, &batch, nullptr), JSFS_OK);

    const std::vector<uint8_t> extra = Pattern(kExtra, 9);
    JSFS_CHECK(fixture.AppendFile(ino, kLen + kExtra, extra.data(), extra.size()));

    JSFS_CHECK_EQ(jsfs_submit(file, &batch, nullptr), JSFS_OK);
    JSFS_CHECK_EQ(jsfs_refresh(file, 1), JSFS_ESTALE);
    JSFS_CHECK_EQ(jsfs_refresh(file, 0), JSFS_OK);

    seg.file_offset = kLen;
    seg.size = kExtra;
    JSFS_CHECK_EQ(jsfs_submit(file, &batch, nullptr), JSFS_OK);
    JSFS_CHECK(std::memcmp(buffer.data(), extra.data(), extra.size()) == 0);

    JSFS_CHECK_EQ(jsfs_close(file, 0), JSFS_OK);
    jsfs_uninit();
    fixture.Cleanup();
}

JSFS_TEST(cabi_register_api)
{
    const uint64_t fsid = NextFsid();
    Fixture fixture(fsid);
    JSFS_CHECK(fixture.Ok());

    jsfs_config_t cfg;
    MakeConfig(&cfg, fsid, fixture.store_addr);
    JSFS_CHECK_EQ(jsfs_init(&cfg), JSFS_OK);

    uint8_t small[64] = {};
    JSFS_CHECK_EQ(jsfs_register_buffer(nullptr, sizeof(small), JSFS_ADDR_HOST), JSFS_EINVAL);
    JSFS_CHECK_EQ(jsfs_register_buffer(small, 0, JSFS_ADDR_HOST), JSFS_EINVAL);
    JSFS_CHECK_EQ(jsfs_register_buffer(small, sizeof(small), JSFS_ADDR_GVA), JSFS_EINVAL);
    JSFS_CHECK_EQ(jsfs_register_buffer(small, sizeof(small), 99), JSFS_EINVAL);
    JSFS_CHECK_EQ(jsfs_register_buffer(small, sizeof(small), JSFS_ADDR_HOST), JSFS_OK);
    JSFS_CHECK_EQ(jsfs_register_buffer(small, sizeof(small), JSFS_ADDR_DEVICE), JSFS_ENODEV);
    JSFS_CHECK_EQ(jsfs_unregister_buffer(nullptr), JSFS_EINVAL);

    jsfs_uninit();
    JSFS_CHECK_EQ(jsfs_register_buffer(small, sizeof(small), JSFS_ADDR_HOST), JSFS_EINVAL);

    fixture.Cleanup();
}

JSFS_TEST_MAIN()
