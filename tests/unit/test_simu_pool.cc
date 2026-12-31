#include "jsfs_test.h"

#include <unistd.h>

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "pool_env.h"
#include "pool_registry.h"

namespace {

using jsfs::Code;
using jsfs::Gva;
using jsfs::Status;
using jsfs::pool::DeviceBatchDesc;
using jsfs::pool::GvaInfo;
using jsfs::pool::IPoolBackend;
using jsfs::pool::Media;
using jsfs::pool::PoolConfig;
using jsfs_test::PoolHost;

constexpr uint64_t k2M = 2ull * 1024 * 1024;
constexpr uint64_t kHostGvaBase = 0x280000000000ull;
constexpr uint64_t kDeviceGvaBase = 0x100000000000ull;

uint64_t NextFsid()
{
    static uint64_t counter = 0;
    return (static_cast<uint64_t>(::getpid()) << 32) | (++counter) |
           (static_cast<uint64_t>(::time(nullptr)) << 12);
}

}  // namespace

JSFS_TEST(registry)
{
    auto simu = jsfs::pool::CreatePoolBackend("simu");
    JSFS_CHECK(simu != nullptr);
    auto unknown = jsfs::pool::CreatePoolBackend("unknown_backend");
    JSFS_CHECK(unknown == nullptr);
}

JSFS_TEST(join_allocate_host)
{
    auto backend = jsfs::pool::CreatePoolBackend("simu");
    JSFS_CHECK(backend != nullptr);
    const uint64_t fsid = NextFsid();
    PoolHost host;
    JSFS_CHECK(host.Start(fsid, 4, 16 * k2M, 8 * k2M));
    Status s = backend->Join(host.Config(fsid, host.first()));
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

    uint8_t probe[16];
    JSFS_CHECK(backend->ReadRange(first.gva, probe, sizeof(probe)).IsOk());
    JSFS_CHECK(backend->WriteRange(first.gva, probe, sizeof(probe)).IsOk());

    JSFS_CHECK(backend->Shutdown().IsOk());
}

JSFS_TEST(join_allocate_device)
{
    auto backend = jsfs::pool::CreatePoolBackend("simu");
    const uint64_t fsid = NextFsid();
    PoolHost host;
    JSFS_CHECK(host.Start(fsid, 4, 8 * k2M, 4 * k2M));
    JSFS_CHECK(backend->Join(host.Config(fsid, host.first())).IsOk());

    GvaInfo dev;
    Status s = backend->Allocate(2 * k2M, Media::DEVICE, &dev);
    JSFS_CHECK(s.IsOk());
    JSFS_CHECK(dev.gva.Value() >= kDeviceGvaBase);
    JSFS_CHECK(dev.gva.Value() < kHostGvaBase);
    JSFS_CHECK_EQ(dev.owner_rank, 0u);

    uint8_t pattern[16] = {};
    JSFS_CHECK(backend->WriteRange(dev.gva, pattern, sizeof(pattern)).IsOk());
    uint8_t back[16] = {};
    JSFS_CHECK(backend->ReadRange(dev.gva, back, sizeof(back)).IsOk());
    JSFS_CHECK(std::memcmp(pattern, back, sizeof(pattern)) == 0);

    auto no_hbm = jsfs::pool::CreatePoolBackend("simu");
    const uint64_t no_hbm_fsid = NextFsid();
    PoolHost host2;
    JSFS_CHECK(host2.Start(no_hbm_fsid, 4, 8 * k2M, 0));
    JSFS_CHECK(no_hbm->Join(host2.Config(no_hbm_fsid, host2.first())).IsOk());
    GvaInfo rejected;
    s = no_hbm->Allocate(2 * k2M, Media::DEVICE, &rejected);
    JSFS_CHECK_EQ(s.code(), Code::Enospc);
}

JSFS_TEST(not_joined_rejects)
{
    auto backend = jsfs::pool::CreatePoolBackend("simu");
    GvaInfo info;
    JSFS_CHECK_EQ(backend->Allocate(2 * k2M, Media::HOST, &info).code(), Code::Einval);
    uint8_t buf[8] = {};
    JSFS_CHECK_EQ(backend->ReadRange(Gva::From(1), buf, sizeof(buf)).code(), Code::Einval);
    JSFS_CHECK_EQ(backend->WriteRange(Gva::From(1), buf, sizeof(buf)).code(), Code::Einval);
    JSFS_CHECK(backend->Shutdown().IsOk());
}

JSFS_TEST(param_mismatch)
{
    auto backend0 = jsfs::pool::CreatePoolBackend("simu");
    const uint64_t fsid = NextFsid();
    PoolHost host;
    JSFS_CHECK(host.Start(fsid, 4, 16 * k2M, 0));
    JSFS_CHECK(backend0->Join(host.Config(fsid, host.first())).IsOk());

    auto backend1 = jsfs::pool::CreatePoolBackend("simu");
    PoolConfig bad_rank = host.Config(fsid, host.first());
    bad_rank.rank_id = 99;
    JSFS_CHECK_EQ(backend1->Join(bad_rank).code(), Code::Einval);

    PoolConfig bad_world = host.Config(fsid, host.first());
    bad_world.world_size = 0;
    JSFS_CHECK_EQ(backend1->Join(bad_world).code(), Code::Einval);

    PoolConfig same = host.Config(fsid, host.first());
    same.rank_id = 1;
    JSFS_CHECK(backend1->Join(same).IsOk());
    JSFS_CHECK(backend1->Shutdown().IsOk());
    JSFS_CHECK(backend0->Shutdown().IsOk());
}

JSFS_TEST(cross_rank_read_write)
{
    auto backend0 = jsfs::pool::CreatePoolBackend("simu");
    auto backend1 = jsfs::pool::CreatePoolBackend("simu");
    const uint64_t fsid = NextFsid();
    PoolHost host;
    JSFS_CHECK(host.Start(fsid, 4, 8 * k2M, 0));
    auto* c1 = host.JoinRank(fsid, 4, 8 * k2M, 0, 1);
    JSFS_CHECK(c1 != nullptr);
    JSFS_CHECK(backend0->Join(host.Config(fsid, host.first())).IsOk());
    JSFS_CHECK(backend1->Join(host.Config(fsid, c1)).IsOk());

    GvaInfo local_block;
    JSFS_CHECK(backend0->Allocate(2 * k2M, Media::HOST, &local_block).IsOk());
    GvaInfo remote_block;
    JSFS_CHECK(backend1->Allocate(2 * k2M, Media::HOST, &remote_block).IsOk());

    const std::string pattern = "jsfs-simu-adapter-pattern";
    JSFS_CHECK(backend0->WriteRange(local_block.gva, pattern.data(), pattern.size()).IsOk());

    DeviceBatchDesc batch;
    const uint64_t srcs[1] = {local_block.gva.Value()};
    const uint64_t dsts[1] = {remote_block.gva.Value()};
    const uint64_t sizes[1] = {pattern.size()};
    batch.sources = srcs;
    batch.destinations = dsts;
    batch.data_sizes = sizes;
    batch.batch_size = 1;
    JSFS_CHECK(backend0->DeviceBatchCopy(batch, nullptr).IsOk());

    char back[64] = {};
    JSFS_CHECK(backend1->ReadRange(remote_block.gva, back, pattern.size()).IsOk());
    JSFS_CHECK(std::memcmp(back, pattern.data(), pattern.size()) == 0);

    JSFS_CHECK_EQ(backend0->ReadRange(Gva::From(0x1000), back, 16).code(), Code::Einval);

    backend0->Shutdown();
    backend1->Shutdown();
}

JSFS_TEST(enospc_rollback)
{
    auto backend = jsfs::pool::CreatePoolBackend("simu");
    const uint64_t fsid = NextFsid();
    PoolHost host;
    JSFS_CHECK(host.Start(fsid, 1, 8 * k2M, 0));
    JSFS_CHECK(backend->Join(host.Config(fsid, host.first())).IsOk());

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
    auto backend0 = jsfs::pool::CreatePoolBackend("simu");
    auto backend1 = jsfs::pool::CreatePoolBackend("simu");
    const uint64_t fsid = NextFsid();
    PoolHost host;
    JSFS_CHECK(host.Start(fsid, 4, 8 * k2M, 4 * k2M));
    auto* c1 = host.JoinRank(fsid, 4, 8 * k2M, 4 * k2M, 1);
    JSFS_CHECK(c1 != nullptr);
    JSFS_CHECK(backend0->Join(host.Config(fsid, host.first())).IsOk());
    JSFS_CHECK(backend1->Join(host.Config(fsid, c1)).IsOk());

    GvaInfo src0;
    GvaInfo src1;
    GvaInfo dev_dst;
    JSFS_CHECK(backend0->Allocate(2 * k2M, Media::HOST, &src0).IsOk());
    JSFS_CHECK(backend1->Allocate(2 * k2M, Media::HOST, &src1).IsOk());
    JSFS_CHECK(backend0->Allocate(2 * k2M, Media::DEVICE, &dev_dst).IsOk());

    JSFS_CHECK(backend0->WriteRange(src0.gva, "batch-copy-segment-0", 20).IsOk());
    JSFS_CHECK(backend1->WriteRange(src1.gva, "batch-copy-segment-1", 20).IsOk());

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

    char back0[32] = {};
    char back1[32] = {};
    JSFS_CHECK(backend0->ReadRange(dev_dst.gva + 8192, back0, 20).IsOk());
    JSFS_CHECK(backend0->ReadRange(dev_dst.gva + 16384, back1, 20).IsOk());
    JSFS_CHECK(std::memcmp(back0, "batch-copy-segment-0", 20) == 0);
    JSFS_CHECK(std::memcmp(back1, "batch-copy-segment-1", 20) == 0);

    DeviceBatchDesc bad;
    bad.sources = nullptr;
    bad.destinations = dev_dsts;
    bad.data_sizes = dev_sizes;
    bad.batch_size = 3;
    JSFS_CHECK_EQ(backend0->DeviceBatchCopy(bad, nullptr).code(), Code::Einval);

    DeviceBatchDesc oob;
    const uint64_t oob_srcs[1] = {src0.gva.Value()};
    const uint64_t oob_dsts[1] = {dev_dst.gva.Value() + 16 * k2M};
    const uint64_t oob_sizes[1] = {16};
    oob.sources = oob_srcs;
    oob.destinations = oob_dsts;
    oob.data_sizes = oob_sizes;
    oob.batch_size = 1;
    JSFS_CHECK_EQ(backend0->DeviceBatchCopy(oob, nullptr).code(), Code::Einval);

    backend0->Shutdown();
    backend1->Shutdown();
}

JSFS_TEST(user_host_segment)
{
    auto backend = jsfs::pool::CreatePoolBackend("simu");
    const uint64_t fsid = NextFsid();
    PoolHost host;
    JSFS_CHECK(host.Start(fsid, 4, 8 * k2M, 4 * k2M));
    JSFS_CHECK(backend->Join(host.Config(fsid, host.first())).IsOk());

    std::vector<uint8_t> src(4096);
    for (size_t i = 0; i < src.size(); ++i) {
        src[i] = static_cast<uint8_t>((i * 29 + 7) & 0xFF);
    }
    using jsfs::pool::AddrType;
    JSFS_CHECK_EQ(backend->RegisterBuffer(nullptr, 4096, AddrType::kHost).code(), Code::Einval);
    JSFS_CHECK_EQ(backend->RegisterBuffer(src.data(), 0, AddrType::kHost).code(), Code::Einval);
    JSFS_CHECK_EQ(backend->RegisterBuffer(src.data(), 4096, AddrType::kDevice).code(),
                  Code::Enodev);
    JSFS_CHECK(backend->RegisterBuffer(src.data(), 4096, AddrType::kHost).IsOk());
    JSFS_CHECK(backend->UnregisterBuffer(src.data()).IsOk());
    JSFS_CHECK(backend->RegisterBuffer(src.data(), 4096, AddrType::kHost).IsOk());

    GvaInfo dev;
    JSFS_CHECK(backend->Allocate(2 * k2M, Media::DEVICE, &dev).IsOk());

    DeviceBatchDesc batch;
    const uint64_t sources[1] = {reinterpret_cast<uint64_t>(src.data())};
    const uint64_t destinations[1] = {dev.gva.Value()};
    const uint64_t sizes[1] = {4096};
    batch.sources = sources;
    batch.destinations = destinations;
    batch.data_sizes = sizes;
    batch.batch_size = 1;
    batch.src_type = static_cast<uint32_t>(AddrType::kHost);
    batch.dst_type = static_cast<uint32_t>(AddrType::kGva);
    JSFS_CHECK(backend->DeviceBatchCopy(batch, nullptr).IsOk());

    DeviceBatchDesc bad;
    bad.sources = sources;
    bad.destinations = destinations;
    bad.data_sizes = sizes;
    bad.batch_size = 1;
    bad.src_type = static_cast<uint32_t>(AddrType::kDevice);
    bad.dst_type = static_cast<uint32_t>(AddrType::kGva);
    JSFS_CHECK_EQ(backend->DeviceBatchCopy(bad, nullptr).code(), Code::Enodev);

    std::vector<uint8_t> back(4096, 0);
    JSFS_CHECK(backend->ReadRange(dev.gva, back.data(), back.size()).IsOk());
    JSFS_CHECK(back == src);

    std::vector<uint8_t> expect(src.begin() + 16, src.begin() + 16 + 256);
    std::vector<uint8_t> out(256, 0);
    const uint64_t reverse_dst[1] = {reinterpret_cast<uint64_t>(out.data())};
    const uint64_t reverse_src[1] = {dev.gva.Value() + 16};
    const uint64_t rsize[1] = {256};
    batch.sources = reverse_src;
    batch.destinations = reverse_dst;
    batch.data_sizes = rsize;
    batch.batch_size = 1;
    batch.src_type = static_cast<uint32_t>(AddrType::kGva);
    batch.dst_type = static_cast<uint32_t>(AddrType::kHost);
    JSFS_CHECK(backend->DeviceBatchCopy(batch, nullptr).IsOk());
    JSFS_CHECK(out == expect);

    backend->Shutdown();
}

JSFS_TEST_MAIN()
