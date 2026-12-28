#include "jsfs_test.h"

#include <unistd.h>

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "pool_registry.h"

namespace {

using jsfs::Code;
using jsfs::Gva;
using jsfs::Status;
using jsfs::pool::DeviceBatchDesc;
using jsfs::pool::GvaInfo;
using jsfs::pool::HostBatchDesc;
using jsfs::pool::IPoolBackend;
using jsfs::pool::LocalView;
using jsfs::pool::Media;
using jsfs::pool::PoolConfig;

constexpr uint64_t k2M = 2ull * 1024 * 1024;
constexpr uint64_t kHostGvaBase = 0x280000000000ull;
constexpr uint64_t kDeviceGvaBase = 0x100000000000ull;

uint64_t NextFsid()
{
    static uint64_t counter = 0;
    return (static_cast<uint64_t>(::getpid()) << 32) | (++counter);
}

PoolConfig MakeConfig(uint64_t fsid, uint32_t rank, uint64_t dram, uint64_t hbm)
{
    PoolConfig config;
    config.fsid = fsid;
    config.world_size = 4;
    config.rank_id = rank;
    config.max_dram_size = dram;
    config.max_hbm_size = hbm;
    return config;
}

}  // namespace

JSFS_TEST(registry)
{
    auto shm = jsfs::pool::CreatePoolBackend("posix_shm");
    JSFS_CHECK(shm != nullptr);
    auto unknown = jsfs::pool::CreatePoolBackend("unknown_backend");
    JSFS_CHECK(unknown == nullptr);
}

JSFS_TEST(join_allocate_host)
{
    auto backend = jsfs::pool::CreatePoolBackend("posix_shm");
    JSFS_CHECK(backend != nullptr);
    const uint64_t fsid = NextFsid();
    Status s = backend->Join(MakeConfig(fsid, 0, 16 * k2M, 8 * k2M));
    JSFS_CHECK(s.IsOk());

    GvaInfo first;
    s = backend->Allocate(2 * k2M, Media::HOST, &first);
    JSFS_CHECK(s.IsOk());
    JSFS_CHECK_EQ(first.owner_rank, 0u);
    JSFS_CHECK_EQ(first.gva.Value() % k2M, 0u);
    JSFS_CHECK_EQ(first.gva.Value(), kHostGvaBase);

    GvaInfo second;
    s = backend->Allocate(2 * k2M, Media::HOST, &second);
    JSFS_CHECK(s.IsOk());
    JSFS_CHECK_EQ(second.gva.Value(), kHostGvaBase + 2 * k2M);

    GvaInfo third;
    s = backend->Allocate(2 * k2M, Media::HOST, &third);
    JSFS_CHECK(s.IsOk());
    JSFS_CHECK_EQ(third.gva.Value(), kHostGvaBase + 4 * k2M);

    GvaInfo bad_zero;
    s = backend->Allocate(0, Media::HOST, &bad_zero);
    JSFS_CHECK_EQ(s.code(), Code::Einval);

    GvaInfo bad_align;
    s = backend->Allocate(3 * k2M + 1, Media::HOST, &bad_align);
    JSFS_CHECK_EQ(s.code(), Code::Einval);

    GvaInfo bad_size;
    s = backend->Allocate(32 * k2M, Media::HOST, &bad_size);
    JSFS_CHECK_EQ(s.code(), Code::Enospc);

    JSFS_CHECK(backend->Shutdown().IsOk());
}

JSFS_TEST(join_allocate_device)
{
    auto backend = jsfs::pool::CreatePoolBackend("posix_shm");
    const uint64_t fsid = NextFsid();
    JSFS_CHECK(backend->Join(MakeConfig(fsid, 0, 8 * k2M, 4 * k2M)).IsOk());

    GvaInfo dev;
    Status s = backend->Allocate(2 * k2M, Media::DEVICE, &dev);
    JSFS_CHECK(s.IsOk());
    JSFS_CHECK(dev.gva.Value() >= kDeviceGvaBase);
    JSFS_CHECK(dev.gva.Value() < kHostGvaBase);
    JSFS_CHECK_EQ(dev.owner_rank, 0u);

    auto no_hbm = jsfs::pool::CreatePoolBackend("posix_shm");
    JSFS_CHECK(no_hbm->Join(MakeConfig(NextFsid(), 0, 8 * k2M, 0)).IsOk());
    GvaInfo rejected;
    s = no_hbm->Allocate(2 * k2M, Media::DEVICE, &rejected);
    JSFS_CHECK_EQ(s.code(), Code::Enodev);
}

JSFS_TEST(not_joined_rejects)
{
    auto backend = jsfs::pool::CreatePoolBackend("posix_shm");
    GvaInfo info;
    JSFS_CHECK_EQ(backend->Allocate(2 * k2M, Media::HOST, &info).code(), Code::Einval);
    JSFS_CHECK_EQ(backend->Copy(Gva::From(1), Gva::From(2), 8, 0).code(), Code::Einval);
    JSFS_CHECK_EQ(backend->GvaToLocalPtr(Gva::From(1), nullptr).code(), Code::Einval);
    JSFS_CHECK(backend->Shutdown().IsOk());
}

JSFS_TEST(param_mismatch)
{
    auto backend0 = jsfs::pool::CreatePoolBackend("posix_shm");
    const uint64_t fsid = NextFsid();
    JSFS_CHECK(backend0->Join(MakeConfig(fsid, 0, 16 * k2M, 0)).IsOk());

    auto backend1 = jsfs::pool::CreatePoolBackend("posix_shm");
    PoolConfig mismatched = MakeConfig(fsid, 1, 8 * k2M, 0);
    JSFS_CHECK_EQ(backend1->Join(mismatched).code(), Code::Einval);

    PoolConfig same = MakeConfig(fsid, 1, 16 * k2M, 0);
    JSFS_CHECK(backend1->Join(same).IsOk());
    JSFS_CHECK(backend1->Shutdown().IsOk());
    JSFS_CHECK(backend0->Shutdown().IsOk());
}

JSFS_TEST(local_remote_semantics)
{
    auto backend0 = jsfs::pool::CreatePoolBackend("posix_shm");
    auto backend1 = jsfs::pool::CreatePoolBackend("posix_shm");
    const uint64_t fsid = NextFsid();
    JSFS_CHECK(backend0->Join(MakeConfig(fsid, 0, 8 * k2M, 0)).IsOk());
    JSFS_CHECK(backend1->Join(MakeConfig(fsid, 1, 8 * k2M, 0)).IsOk());

    GvaInfo local_block;
    JSFS_CHECK(backend0->Allocate(2 * k2M, Media::HOST, &local_block).IsOk());
    GvaInfo remote_block;
    JSFS_CHECK(backend1->Allocate(2 * k2M, Media::HOST, &remote_block).IsOk());

    LocalView local_view;
    JSFS_CHECK(backend0->GvaToLocalPtr(local_block.gva, &local_view).IsOk());
    JSFS_CHECK_EQ(local_view.rank, 0u);
    const std::string pattern = "jsfs-shm-adapter-pattern";
    std::memcpy(local_view.ptr, pattern.data(), pattern.size());

    LocalView rejected;
    JSFS_CHECK_EQ(backend0->GvaToLocalPtr(remote_block.gva, &rejected).code(), Code::Einval);
    JSFS_CHECK_EQ(backend1->GvaToLocalPtr(local_block.gva, &rejected).code(), Code::Einval);

    JSFS_CHECK(backend0->Copy(local_block.gva, remote_block.gva, pattern.size(), 0).IsOk());

    LocalView remote_view;
    JSFS_CHECK(backend1->GvaToLocalPtr(remote_block.gva, &remote_view).IsOk());
    JSFS_CHECK_EQ(remote_view.rank, 1u);
    JSFS_CHECK(std::memcmp(remote_view.ptr, pattern.data(), pattern.size()) == 0);

    JSFS_CHECK_EQ(backend0->Copy(local_block.gva, remote_block.gva, 64 * k2M, 0).code(), Code::Einval);

    backend0->Shutdown();
    backend1->Shutdown();
}

JSFS_TEST(enospc_rollback)
{
    auto backend = jsfs::pool::CreatePoolBackend("posix_shm");
    const uint64_t fsid = NextFsid();
    PoolConfig config = MakeConfig(fsid, 0, 8 * k2M, 0);
    config.world_size = 1;
    config.rank_id = 0;
    JSFS_CHECK(backend->Join(config).IsOk());

    GvaInfo first;
    JSFS_CHECK(backend->Allocate(2 * k2M, Media::HOST, &first).IsOk());
    GvaInfo second;
    JSFS_CHECK(backend->Allocate(2 * k2M, Media::HOST, &second).IsOk());

    GvaInfo oversized;
    JSFS_CHECK_EQ(backend->Allocate(6 * k2M, Media::HOST, &oversized).code(), Code::Enospc);

    GvaInfo recovered;
    JSFS_CHECK(backend->Allocate(4 * k2M, Media::HOST, &recovered).IsOk());
    JSFS_CHECK_EQ(recovered.gva.Value(), kHostGvaBase + 4 * k2M);

    backend->Shutdown();
}

JSFS_TEST(batch_and_device_copy)
{
    auto backend0 = jsfs::pool::CreatePoolBackend("posix_shm");
    auto backend1 = jsfs::pool::CreatePoolBackend("posix_shm");
    const uint64_t fsid = NextFsid();
    JSFS_CHECK(backend0->Join(MakeConfig(fsid, 0, 8 * k2M, 4 * k2M)).IsOk());
    JSFS_CHECK(backend1->Join(MakeConfig(fsid, 1, 8 * k2M, 4 * k2M)).IsOk());

    GvaInfo src0;
    GvaInfo src1;
    GvaInfo dev_dst;
    JSFS_CHECK(backend0->Allocate(2 * k2M, Media::HOST, &src0).IsOk());
    JSFS_CHECK(backend1->Allocate(2 * k2M, Media::HOST, &src1).IsOk());
    JSFS_CHECK(backend0->Allocate(2 * k2M, Media::DEVICE, &dev_dst).IsOk());

    LocalView s0;
    LocalView s1;
    JSFS_CHECK(backend0->GvaToLocalPtr(src0.gva, &s0).IsOk());
    JSFS_CHECK(backend1->GvaToLocalPtr(src1.gva, &s1).IsOk());
    std::memcpy(s0.ptr, "batch-copy-segment-0", 20);
    std::memcpy(s1.ptr, "batch-copy-segment-1", 20);

    HostBatchDesc batch;
    const uint64_t srcs[2] = {src0.gva.Value(), src1.gva.Value()};
    const uint64_t dsts[2] = {dev_dst.gva.Value(), dev_dst.gva.Value() + 4096};
    const uint64_t sizes[2] = {20, 20};
    batch.src = srcs;
    batch.dst = dsts;
    batch.sizes = sizes;
    batch.count = 2;
    JSFS_CHECK(backend0->BatchCopy(batch).IsOk());

    DeviceBatchDesc dev_batch;
    const uint64_t dev_srcs[3] = {src0.gva.Value(), src1.gva.Value(), src0.gva.Value() + 4096};
    const uint64_t dev_dsts[3] = {dev_dst.gva.Value() + 8192, dev_dst.gva.Value() + 16384,
                                  dev_dst.gva.Value() + 24576};
    const uint64_t dev_sizes[3] = {20, 20, 4};
    dev_batch.sources = dev_srcs;
    dev_batch.destinations = dev_dsts;
    dev_batch.data_sizes = dev_sizes;
    dev_batch.batch_size = 3;
    JSFS_CHECK(backend0->DeviceBatchCopy(dev_batch, nullptr).IsOk());
    JSFS_CHECK(backend0->Wait().IsOk());

    LocalView dd;
    JSFS_CHECK(backend0->GvaToLocalPtr(dev_dst.gva, &dd).IsOk());
    JSFS_CHECK(std::memcmp(static_cast<char*>(dd.ptr) + 8192, "batch-copy-segment-0", 20) == 0);
    JSFS_CHECK(std::memcmp(static_cast<char*>(dd.ptr) + 16384, "batch-copy-segment-1", 20) == 0);

    HostBatchDesc bad;
    bad.src = nullptr;
    bad.dst = dsts;
    bad.sizes = sizes;
    bad.count = 2;
    JSFS_CHECK_EQ(backend0->BatchCopy(bad).code(), Code::Einval);

    HostBatchDesc oob;
    const uint64_t oob_srcs[1] = {src0.gva.Value()};
    const uint64_t oob_dsts[1] = {dev_dst.gva.Value() + 16 * k2M};
    const uint64_t oob_sizes[1] = {16};
    oob.src = oob_srcs;
    oob.dst = oob_dsts;
    oob.sizes = oob_sizes;
    oob.count = 1;
    JSFS_CHECK_EQ(backend0->BatchCopy(oob).code(), Code::Einval);

    backend0->Shutdown();
    backend1->Shutdown();
}

JSFS_TEST_MAIN()
