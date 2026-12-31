#include "jsfs_test.h"

#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "mf_pool_backend.h"
#include "pool_registry.h"
#include "pool_server.h"
#include "poold_client.h"

namespace {

using jsfs::Code;
using jsfs::Gva;
using jsfs::Status;
using jsfs::pool::BatchTicket;
using jsfs::pool::DeviceBatchDesc;
using jsfs::pool::AddrType;
using jsfs::pool::EngineCounters;
using jsfs::pool::GvaInfo;
using jsfs::pool::IRoundExecutor;
using jsfs::pool::Media;
using jsfs::pool::MfPoolBackend;
using jsfs::pool::PooldClient;
using jsfs::pool::PoolConfig;
using jsfs::pool::PoolServer;
using jsfs::pool::RoundSegment;

constexpr uint64_t k2M = 2ull * 1024 * 1024;
constexpr uint64_t kDram = 64ull * 1024 * 1024;
constexpr uint64_t kHbm = 32ull * 1024 * 1024;
constexpr uint64_t kHostGvaBase = 0x280000000000ull;
constexpr uint64_t kDeviceGvaBase = 0x100000000000ull;

uint64_t NextFsid()
{
    static uint64_t counter = 0;
    return (static_cast<uint64_t>(::getpid()) << 32) | (++counter);
}

PoolConfig MakeConfig(uint64_t fsid, PooldClient* poold)
{
    PoolConfig config;
    config.fsid = fsid;
    config.world_size = poold->world();
    config.rank_id = poold->rank();
    config.max_dram_size = poold->max_dram();
    config.max_hbm_size = poold->max_hbm();
    config.poold = poold;
    return config;
}

Gva HGva(uint32_t rank, uint64_t offset)
{
    return Gva::From(kHostGvaBase + static_cast<uint64_t>(rank) * kDram + offset);
}

Gva DGva(uint32_t rank, uint64_t offset)
{
    return Gva::From(kDeviceGvaBase + static_cast<uint64_t>(rank) * kHbm + offset);
}

class PoolHost {
public:
    ~PoolHost()
    {
        for (auto it = clients_.rbegin(); it != clients_.rend(); ++it) {
            (*it)->Leave();
            (*it)->Close();
        }
        server_.Stop();
    }

    PooldClient* CreateAndJoin(uint64_t fsid, uint32_t world, uint32_t requested_rank)
    {
        if (!server_.Start("127.0.0.1", 0).IsOk()) {
            return nullptr;
        }
        auto client = std::make_unique<PooldClient>();
        if (client->Connect("127.0.0.1", server_.port()).IsError()) {
            return nullptr;
        }
        Status s = client->Create(fsid, world, kDram, kHbm);
        if (s.IsError() && s.code() != Code::Ebusy && s.code() != Code::Eexists) {
            client->Close();
            return nullptr;
        }
        if (client->Join(fsid, requested_rank, 60000).IsError()) {
            client->Close();
            return nullptr;
        }
        clients_.emplace_back(std::move(client));
        return clients_.back().get();
    }

    PooldClient* Join(uint64_t fsid, uint32_t requested_rank)
    {
        auto client = std::make_unique<PooldClient>();
        if (client->Connect("127.0.0.1", server_.port()).IsError()) {
            return nullptr;
        }
        if (client->Join(fsid, requested_rank, 60000).IsError()) {
            client->Close();
            return nullptr;
        }
        clients_.emplace_back(std::move(client));
        return clients_.back().get();
    }

private:
    PoolServer server_;
    std::vector<std::unique_ptr<PooldClient>> clients_;
};

class FailSegExecutor final : public IRoundExecutor {
public:
    PooldClient* poold = nullptr;
    uint32_t fail_seg = 0;
    uint64_t calls = 0;

    Status ExecuteRound(const RoundSegment* segments, uint32_t count,
                        uint32_t* failed_index) override
    {
        calls += 1;
        for (uint32_t i = 0; i < count; ++i) {
            const RoundSegment& seg = segments[i];
            if (seg.seg_index == fail_seg) {
                *failed_index = i;
                return Status::Error(Code::Eio, "injected failure");
            }
            const Status s = CopySeg(seg);
            if (s.IsError()) {
                *failed_index = i;
                return s;
            }
        }
        return Status::Error(Code::Eio, "injected failure");
    }

private:
    Status CopySeg(const RoundSegment& seg)
    {
        std::vector<uint8_t> staging;
        if (seg.is_zero) {
            staging.assign(static_cast<size_t>(seg.size), 0);
            return poold->WriteRange(Gva::From(seg.dst_gva), staging.data(), seg.size);
        }
        const bool src_gva = seg.src_type == static_cast<uint32_t>(AddrType::kGva);
        const bool dst_gva = seg.dst_type == static_cast<uint32_t>(AddrType::kGva);
        if (!src_gva && !dst_gva) {
            std::memcpy(seg.dst, seg.src, static_cast<size_t>(seg.size));
            return Status::Ok();
        }
        if (!src_gva) {
            return poold->WriteRange(Gva::From(seg.dst_gva), seg.src, seg.size);
        }
        if (!dst_gva) {
            return poold->ReadRange(Gva::From(seg.src_gva), seg.dst, seg.size);
        }
        staging.resize(static_cast<size_t>(seg.size));
        Status s = poold->ReadRange(Gva::From(seg.src_gva), staging.data(), seg.size);
        if (s.IsError()) {
            return s;
        }
        return poold->WriteRange(Gva::From(seg.dst_gva), staging.data(), seg.size);
    }
};

}  // namespace

JSFS_TEST(mf_join_allocate)
{
    const uint64_t fsid = NextFsid();
    PoolHost host;
    PooldClient* poold0 = host.CreateAndJoin(fsid, 4, 0);
    JSFS_CHECK(poold0 != nullptr);
    auto backend = jsfs::pool::CreatePoolBackend("mf");
    JSFS_CHECK(backend != nullptr);
    JSFS_CHECK(backend->Join(MakeConfig(fsid, poold0)).IsOk());

    Status s = backend->Join(MakeConfig(fsid, poold0));
    JSFS_CHECK_EQ(s.code(), Code::Ebusy);

    GvaInfo info;
    JSFS_CHECK(backend->Allocate(k2M, Media::HOST, &info).IsOk());
    JSFS_CHECK_EQ(info.gva, HGva(0, 0));
    JSFS_CHECK_EQ(info.owner_rank, 0u);
    JSFS_CHECK_EQ(info.size, k2M);

    JSFS_CHECK(backend->Allocate(k2M, Media::HOST, &info).IsOk());
    JSFS_CHECK_EQ(info.gva, HGva(0, k2M));

    JSFS_CHECK(backend->Allocate(k2M, Media::DEVICE, &info).IsOk());
    JSFS_CHECK_EQ(info.gva, DGva(0, 0));

    Status bad = backend->Allocate(4096, Media::HOST, &info);
    JSFS_CHECK_EQ(bad.code(), Code::Einval);

    PooldClient* poold2 = host.Join(fsid, 2);
    JSFS_CHECK(poold2 != nullptr);
    auto other = jsfs::pool::CreatePoolBackend("mf");
    JSFS_CHECK(other->Join(MakeConfig(fsid, poold2)).IsOk());
    JSFS_CHECK(other->Allocate(k2M, Media::HOST, &info).IsOk());
    JSFS_CHECK_EQ(info.gva, HGva(2, 0));

    PooldClient* poold3 = host.Join(fsid, 3);
    JSFS_CHECK(poold3 != nullptr);
    PoolConfig mismatch = MakeConfig(fsid, poold3);
    mismatch.max_dram_size = kDram * 2;
    auto stranger = jsfs::pool::CreatePoolBackend("mf");
    JSFS_CHECK_EQ(stranger->Join(mismatch).code(), Code::Einval);

    backend->Shutdown();
    other->Shutdown();
}

JSFS_TEST(mf_local_ptr)
{
    const uint64_t fsid = NextFsid();
    PoolHost host;
    PooldClient* poold0 = host.CreateAndJoin(fsid, 4, 0);
    JSFS_CHECK(poold0 != nullptr);
    auto backend = jsfs::pool::CreatePoolBackend("mf");
    JSFS_CHECK(backend->Join(MakeConfig(fsid, poold0)).IsOk());

    uint8_t buf[16] = {};
    JSFS_CHECK(backend->ReadRange(HGva(0, 0x1000), buf, sizeof(buf)).IsOk());
    JSFS_CHECK(backend->WriteRange(HGva(0, 0x1000), buf, sizeof(buf)).IsOk());

    Status s = backend->ReadRange(HGva(1, 0x1000), buf, sizeof(buf));
    JSFS_CHECK(s.IsOk());

    JSFS_CHECK(backend->ReadRange(DGva(0, 0x1000), buf, sizeof(buf)).IsOk());
    JSFS_CHECK(backend->WriteRange(DGva(0, 0x1000), buf, sizeof(buf)).IsOk());

    Status below = backend->ReadRange(Gva::From(0x1000), buf, sizeof(buf));
    JSFS_CHECK_EQ(below.code(), Code::Einval);

    backend->Shutdown();
}

JSFS_TEST(mf_copy_semantics)
{
    const uint64_t fsid = NextFsid();
    PoolHost host;
    PooldClient* poold0 = host.CreateAndJoin(fsid, 4, 0);
    JSFS_CHECK(poold0 != nullptr);
    auto backend = jsfs::pool::CreatePoolBackend("mf");
    JSFS_CHECK(backend->Join(MakeConfig(fsid, poold0)).IsOk());

    std::vector<uint8_t> pattern(4096, 0xAB);
    JSFS_CHECK(backend->WriteRange(HGva(0, 0), pattern.data(), pattern.size()).IsOk());

    std::vector<uint8_t> back(4096, 0);
    JSFS_CHECK(backend->ReadRange(HGva(0, 0), back.data(), back.size()).IsOk());
    JSFS_CHECK(back == pattern);

    Status range = backend->ReadRange(HGva(0, kDram - 16), back.data(), 4096);
    JSFS_CHECK_EQ(range.code(), Code::Einval);

    backend->Shutdown();
}

JSFS_TEST(mf_batch_copy)
{
    const uint64_t fsid = NextFsid();
    PoolHost host;
    PooldClient* poold0 = host.CreateAndJoin(fsid, 4, 0);
    JSFS_CHECK(poold0 != nullptr);
    auto backend = jsfs::pool::CreatePoolBackend("mf");
    JSFS_CHECK(backend->Join(MakeConfig(fsid, poold0)).IsOk());

    std::vector<uint8_t> pattern(4096);
    for (uint32_t i = 0; i < pattern.size(); ++i) {
        pattern[i] = static_cast<uint8_t>(i * 7);
    }
    JSFS_CHECK(backend->WriteRange(HGva(0, 0), pattern.data(), pattern.size()).IsOk());

    jsfs::pool::DeviceBatchDesc batch;
    const uint64_t src[3] = {HGva(0, 0).Value(), HGva(0, 0x100).Value(), HGva(0, 0x200).Value()};
    const uint64_t dst[3] = {HGva(0, 0x1000).Value(), HGva(0, 0x1100).Value(),
                             HGva(0, 0x1200).Value()};
    const uint64_t sizes[3] = {256, 256, 256};
    batch.sources = src;
    batch.destinations = dst;
    batch.data_sizes = sizes;
    batch.batch_size = 3;
    JSFS_CHECK(backend->DeviceBatchCopy(batch, nullptr).IsOk());

    std::vector<uint8_t> out(768, 0);
    JSFS_CHECK(backend->ReadRange(HGva(0, 0x1000), out.data(), out.size()).IsOk());
    bool all_equal = true;
    for (uint32_t i = 0; i < 768; ++i) {
        if (out[i] != pattern[i]) {
            all_equal = false;
        }
    }
    JSFS_CHECK(all_equal);

    backend->Shutdown();
}

JSFS_TEST(mf_device_batch_basic)
{
    const uint64_t fsid = NextFsid();
    PoolHost host;
    PooldClient* poold0 = host.CreateAndJoin(fsid, 4, 0);
    JSFS_CHECK(poold0 != nullptr);
    auto backend = jsfs::pool::CreatePoolBackend("mf");
    JSFS_CHECK(backend->Join(MakeConfig(fsid, poold0)).IsOk());

    const uint32_t kSegs = 16;
    const uint64_t kSegSize = 4096;
    std::vector<uint64_t> src(kSegs);
    std::vector<uint64_t> dst(kSegs);
    std::vector<uint64_t> sizes(kSegs, kSegSize);
    for (uint32_t i = 0; i < kSegs; ++i) {
        src[i] = HGva(0, i * kSegSize).Value();
        dst[i] = DGva(0, i * kSegSize).Value();
    }

    std::vector<uint8_t> pattern(static_cast<size_t>(kSegs) * kSegSize);
    for (size_t i = 0; i < pattern.size(); ++i) {
        pattern[i] = static_cast<uint8_t>((i * 31 + 5) & 0xFF);
    }
    JSFS_CHECK(backend->WriteRange(HGva(0, 0), pattern.data(), pattern.size()).IsOk());

    DeviceBatchDesc batch;
    batch.sources = src.data();
    batch.destinations = dst.data();
    batch.data_sizes = sizes.data();
    batch.batch_size = kSegs;
    JSFS_CHECK(backend->DeviceBatchCopy(batch, nullptr).IsOk());

    std::vector<uint8_t> device_bytes(pattern.size(), 0);
    JSFS_CHECK(backend->ReadRange(DGva(0, 0), device_bytes.data(), device_bytes.size()).IsOk());
    JSFS_CHECK(device_bytes == pattern);

    std::vector<uint64_t> rev_src = dst;
    std::vector<uint64_t> rev_dst(kSegs);
    for (uint32_t i = 0; i < kSegs; ++i) {
        rev_dst[i] = HGva(0, 0x10000 + i * kSegSize).Value();
    }
    batch.sources = rev_src.data();
    batch.destinations = rev_dst.data();
    JSFS_CHECK(backend->DeviceBatchCopy(batch, nullptr).IsOk());

    std::vector<uint8_t> host_back(kSegSize, 0);
    JSFS_CHECK(backend->ReadRange(HGva(0, 0x10000), host_back.data(), host_back.size()).IsOk());
    JSFS_CHECK(std::memcmp(host_back.data(), device_bytes.data(), kSegSize) == 0);

    auto* mf = static_cast<MfPoolBackend*>(backend.get());
    EngineCounters c = mf->counters();
    JSFS_CHECK_EQ(c.batches, 2ull);
    JSFS_CHECK_EQ(c.segments_copied, 2ull * kSegs);

    backend->Shutdown();
}

JSFS_TEST(mf_device_batch_rounds)
{
    const uint64_t fsid = NextFsid();
    PoolHost host;
    PooldClient* poold0 = host.CreateAndJoin(fsid, 4, 0);
    JSFS_CHECK(poold0 != nullptr);
    auto backend = jsfs::pool::CreatePoolBackend("mf");
    JSFS_CHECK(backend->Join(MakeConfig(fsid, poold0)).IsOk());

    const uint32_t kSegs = 3000;
    const uint64_t kSegSize = 64;
    std::vector<uint64_t> src(kSegs);
    std::vector<uint64_t> dst(kSegs);
    std::vector<uint64_t> sizes(kSegs, kSegSize);
    for (uint32_t i = 0; i < kSegs; ++i) {
        src[i] = HGva(0, i * kSegSize).Value();
        dst[i] = DGva(0, i * kSegSize).Value();
    }

    std::vector<uint8_t> pattern(static_cast<size_t>(kSegs) * kSegSize);
    for (size_t i = 0; i < pattern.size(); ++i) {
        pattern[i] = static_cast<uint8_t>(i & 0xFF);
    }
    JSFS_CHECK(backend->WriteRange(HGva(0, 0), pattern.data(), pattern.size()).IsOk());

    DeviceBatchDesc batch;
    batch.sources = src.data();
    batch.destinations = dst.data();
    batch.data_sizes = sizes.data();
    batch.batch_size = kSegs;
    JSFS_CHECK(backend->DeviceBatchCopy(batch, nullptr).IsOk());

    auto* mf = static_cast<MfPoolBackend*>(backend.get());
    BatchTicket ticket;
    JSFS_CHECK(mf->QueryLastTicket(&ticket).IsOk());
    JSFS_CHECK_EQ(ticket.batch_id, 1ull);
    JSFS_CHECK_EQ(ticket.segs_total, kSegs);
    JSFS_CHECK_EQ(ticket.segs_done, kSegs);
    JSFS_CHECK_EQ(ticket.segs_failed, 0u);
    JSFS_CHECK_EQ(ticket.rounds_total, 3u);
    JSFS_CHECK_EQ(ticket.rounds_done, 3u);
    JSFS_CHECK_EQ(ticket.error_code, 0u);
    JSFS_CHECK_EQ(ticket.error_seg, jsfs::pool::kEngineInvalidSeg);
    JSFS_CHECK(ticket.complete_ns != 0);
    JSFS_CHECK(ticket.submit_ns != 0);

    EngineCounters c = mf->counters();
    JSFS_CHECK_EQ(c.rounds_executed, 3ull);
    JSFS_CHECK_EQ(c.segments_copied, kSegs);
    JSFS_CHECK_EQ(c.validations, 1ull);
    JSFS_CHECK_EQ(c.fingerprint_hits, 0ull);

    std::vector<uint8_t> device_bytes(pattern.size(), 0);
    JSFS_CHECK(backend->ReadRange(DGva(0, 0), device_bytes.data(), device_bytes.size()).IsOk());
    JSFS_CHECK(device_bytes == pattern);

    JSFS_CHECK(backend->Wait().IsOk());

    backend->Shutdown();
}

JSFS_TEST(mf_device_batch_no_upper_bound)
{
    const uint64_t fsid = NextFsid();
    PoolHost host;
    PooldClient* poold0 = host.CreateAndJoin(fsid, 4, 0);
    JSFS_CHECK(poold0 != nullptr);
    auto backend = jsfs::pool::CreatePoolBackend("mf");
    JSFS_CHECK(backend->Join(MakeConfig(fsid, poold0)).IsOk());

    const uint32_t kSegs = 5000;
    std::vector<uint64_t> src(kSegs);
    std::vector<uint64_t> dst(kSegs);
    std::vector<uint64_t> sizes(kSegs, 32);
    for (uint32_t i = 0; i < kSegs; ++i) {
        src[i] = HGva(0, i * 32ull).Value();
        dst[i] = DGva(0, i * 32ull).Value();
    }

    DeviceBatchDesc batch;
    batch.sources = src.data();
    batch.destinations = dst.data();
    batch.data_sizes = sizes.data();
    batch.batch_size = kSegs;
    JSFS_CHECK(backend->DeviceBatchCopy(batch, nullptr).IsOk());

    auto* mf = static_cast<MfPoolBackend*>(backend.get());
    BatchTicket ticket;
    JSFS_CHECK(mf->QueryLastTicket(&ticket).IsOk());
    JSFS_CHECK_EQ(ticket.segs_done, kSegs);
    JSFS_CHECK_EQ(ticket.rounds_total, 5u);

    backend->Shutdown();
}

JSFS_TEST(mf_device_batch_validation_reject)
{
    const uint64_t fsid = NextFsid();
    PoolHost host;
    PooldClient* poold0 = host.CreateAndJoin(fsid, 4, 0);
    JSFS_CHECK(poold0 != nullptr);
    auto backend = jsfs::pool::CreatePoolBackend("mf");
    JSFS_CHECK(backend->Join(MakeConfig(fsid, poold0)).IsOk());

    std::vector<uint8_t> zeros(4096, 0);
    JSFS_CHECK(backend->WriteRange(DGva(0, 0), zeros.data(), zeros.size()).IsOk());

    {
        std::vector<uint64_t> src = {HGva(0, 0).Value()};
        std::vector<uint64_t> dst = {DGva(0, 0).Value()};
        std::vector<uint64_t> sizes = {4096};
        DeviceBatchDesc batch;
        batch.sources = src.data();
        batch.destinations = dst.data();
        batch.data_sizes = sizes.data();
        batch.batch_size = 1;
        Status s = backend->DeviceBatchCopy(batch, nullptr);
        JSFS_CHECK_EQ(s.code(), Code::Ok);
    }

    {
        std::vector<uint64_t> src = {Gva::From(0x1000).Value()};
        std::vector<uint64_t> dst = {DGva(0, 0x100).Value()};
        std::vector<uint64_t> sizes = {4096};
        DeviceBatchDesc batch;
        batch.sources = src.data();
        batch.destinations = dst.data();
        batch.data_sizes = sizes.data();
        batch.batch_size = 1;
        Status s = backend->DeviceBatchCopy(batch, nullptr);
        JSFS_CHECK_EQ(s.code(), Code::Einval);
    }

    {
        std::vector<uint64_t> src = {HGva(0, kDram - 8).Value()};
        std::vector<uint64_t> dst = {DGva(0, 0x200).Value()};
        std::vector<uint64_t> sizes = {4096};
        DeviceBatchDesc batch;
        batch.sources = src.data();
        batch.destinations = dst.data();
        batch.data_sizes = sizes.data();
        batch.batch_size = 1;
        Status s = backend->DeviceBatchCopy(batch, nullptr);
        JSFS_CHECK_EQ(s.code(), Code::Einval);
    }

    {
        std::vector<uint64_t> src = {HGva(0, 0).Value()};
        std::vector<uint64_t> dst = {DGva(0, 0x300).Value()};
        std::vector<uint64_t> sizes = {0};
        DeviceBatchDesc batch;
        batch.sources = src.data();
        batch.destinations = dst.data();
        batch.data_sizes = sizes.data();
        batch.batch_size = 1;
        Status s = backend->DeviceBatchCopy(batch, nullptr);
        JSFS_CHECK_EQ(s.code(), Code::Einval);
    }

    std::vector<uint8_t> expect(4096, 0);
    std::vector<uint8_t> got(4096, 1);
    JSFS_CHECK(backend->ReadRange(DGva(0, 0x100), got.data(), got.size()).IsOk());
    JSFS_CHECK(got == expect);
    JSFS_CHECK(backend->ReadRange(DGva(0, 0x200), got.data(), got.size()).IsOk());
    JSFS_CHECK(got == expect);

    auto* mf = static_cast<MfPoolBackend*>(backend.get());
    EngineCounters c = mf->counters();
    JSFS_CHECK_EQ(c.validations, 4ull);
    JSFS_CHECK_EQ(c.fingerprint_hits, 0ull);

    backend->Shutdown();
}

JSFS_TEST(mf_batch_replay)
{
    const uint64_t fsid = NextFsid();
    PoolHost host;
    PooldClient* poold0 = host.CreateAndJoin(fsid, 4, 0);
    JSFS_CHECK(poold0 != nullptr);
    auto backend = jsfs::pool::CreatePoolBackend("mf");
    JSFS_CHECK(backend->Join(MakeConfig(fsid, poold0)).IsOk());

    std::vector<uint8_t> pattern(4096);
    for (uint32_t i = 0; i < pattern.size(); ++i) {
        pattern[i] = static_cast<uint8_t>(i * 11);
    }
    JSFS_CHECK(backend->WriteRange(HGva(0, 0), pattern.data(), pattern.size()).IsOk());

    std::vector<uint64_t> src = {HGva(0, 0).Value()};
    std::vector<uint64_t> dst = {DGva(0, 0).Value()};
    std::vector<uint64_t> sizes = {4096};
    DeviceBatchDesc batch;
    batch.sources = src.data();
    batch.destinations = dst.data();
    batch.data_sizes = sizes.data();
    batch.batch_size = 1;

    auto* mf = static_cast<MfPoolBackend*>(backend.get());
    JSFS_CHECK(backend->DeviceBatchCopy(batch, nullptr).IsOk());
    JSFS_CHECK(backend->DeviceBatchCopy(batch, nullptr).IsOk());

    EngineCounters c = mf->counters();
    JSFS_CHECK_EQ(c.validations, 2ull);
    JSFS_CHECK_EQ(c.fingerprint_hits, 0ull);
    JSFS_CHECK_EQ(c.segments_copied, 2ull);

    std::vector<uint8_t> back(4096, 0);
    JSFS_CHECK(backend->ReadRange(DGva(0, 0), back.data(), back.size()).IsOk());
    JSFS_CHECK(back == pattern);

    JSFS_CHECK(backend->DeviceBatchCopy(batch, nullptr).IsOk());
    JSFS_CHECK(backend->ReadRange(DGva(0, 0), back.data(), back.size()).IsOk());
    JSFS_CHECK(back == pattern);

    backend->Shutdown();
}

JSFS_TEST(mf_guard_outstanding_limit)
{
    const uint64_t fsid = NextFsid();
    PoolHost host;
    PooldClient* poold0 = host.CreateAndJoin(fsid, 4, 0);
    JSFS_CHECK(poold0 != nullptr);
    auto backend = jsfs::pool::CreatePoolBackend("mf");
    JSFS_CHECK(backend->Join(MakeConfig(fsid, poold0)).IsOk());

    std::vector<uint64_t> src = {HGva(0, 0).Value()};
    std::vector<uint64_t> dst = {DGva(0, 0).Value()};
    std::vector<uint64_t> sizes = {4096};
    DeviceBatchDesc batch;
    batch.sources = src.data();
    batch.destinations = dst.data();
    batch.data_sizes = sizes.data();
    batch.batch_size = 1;
    JSFS_CHECK(backend->DeviceBatchCopy(batch, nullptr).IsOk());

    auto* mf = static_cast<MfPoolBackend*>(backend.get());
    mf->DebugAddInflight(jsfs::pool::kEngineOutstandingLimit);
    Status blocked = backend->DeviceBatchCopy(batch, nullptr);
    JSFS_CHECK_EQ(blocked.code(), Code::Eagain);

    EngineCounters c = mf->counters();
    JSFS_CHECK_EQ(c.batches, 1ull);

    JSFS_CHECK(backend->Wait().IsOk());
    JSFS_CHECK(backend->DeviceBatchCopy(batch, nullptr).IsOk());
    c = mf->counters();
    JSFS_CHECK_EQ(c.batches, 2ull);

    backend->Shutdown();
}

JSFS_TEST(mf_executor_partial_failure)
{
    const uint64_t fsid = NextFsid();
    PoolHost host;
    PooldClient* poold0 = host.CreateAndJoin(fsid, 4, 0);
    JSFS_CHECK(poold0 != nullptr);
    auto backend = jsfs::pool::CreatePoolBackend("mf");
    JSFS_CHECK(backend->Join(MakeConfig(fsid, poold0)).IsOk());

    const uint32_t kSegs = 10;
    const uint64_t kSegSize = 256;
    std::vector<uint64_t> src(kSegs);
    std::vector<uint64_t> dst(kSegs);
    std::vector<uint64_t> sizes(kSegs, kSegSize);
    for (uint32_t i = 0; i < kSegs; ++i) {
        src[i] = HGva(0, i * kSegSize).Value();
        dst[i] = DGva(0, i * kSegSize).Value();
    }

    std::vector<uint8_t> pattern(static_cast<size_t>(kSegs) * kSegSize);
    for (size_t i = 0; i < pattern.size(); ++i) {
        pattern[i] = static_cast<uint8_t>((i * 13 + 3) & 0xFF);
    }
    JSFS_CHECK(backend->WriteRange(HGva(0, 0), pattern.data(), pattern.size()).IsOk());
    std::vector<uint8_t> zeros(pattern.size(), 0);
    JSFS_CHECK(backend->WriteRange(DGva(0, 0), zeros.data(), zeros.size()).IsOk());

    auto* mf = static_cast<MfPoolBackend*>(backend.get());
    auto executor = std::make_shared<FailSegExecutor>();
    executor->poold = poold0;
    executor->fail_seg = 5;
    mf->SetRoundExecutorForTest(executor);

    DeviceBatchDesc batch;
    batch.sources = src.data();
    batch.destinations = dst.data();
    batch.data_sizes = sizes.data();
    batch.batch_size = kSegs;
    Status s = backend->DeviceBatchCopy(batch, nullptr);
    JSFS_CHECK_EQ(s.code(), Code::Eio);
    JSFS_CHECK_EQ(executor->calls, 1ull);

    mf->SetRoundExecutorForTest(nullptr);

    BatchTicket ticket;
    JSFS_CHECK(mf->QueryLastTicket(&ticket).IsOk());
    JSFS_CHECK_EQ(ticket.segs_total, kSegs);
    JSFS_CHECK_EQ(ticket.segs_done, 5u);
    JSFS_CHECK_EQ(ticket.segs_failed, kSegs - 5);
    JSFS_CHECK_EQ(ticket.error_code, static_cast<uint32_t>(Code::Eio));
    JSFS_CHECK_EQ(ticket.error_seg, 5u);
    JSFS_CHECK(ticket.complete_ns != 0);

    std::vector<uint8_t> dest(pattern.size(), 0);
    JSFS_CHECK(backend->ReadRange(DGva(0, 0), dest.data(), dest.size()).IsOk());
    bool hole_zero = true;
    for (uint32_t i = 5 * kSegSize; i < pattern.size(); ++i) {
        if (dest[i] != 0) {
            hole_zero = false;
        }
    }
    JSFS_CHECK(hole_zero);
    bool others_equal = true;
    for (uint32_t seg = 0; seg < 5; ++seg) {
        for (uint32_t i = 0; i < kSegSize; ++i) {
            if (dest[seg * kSegSize + i] != pattern[seg * kSegSize + i]) {
                others_equal = false;
            }
        }
    }
    JSFS_CHECK(others_equal);

    backend->Shutdown();
}

JSFS_TEST(mf_multi_rank_concurrent)
{
    const uint64_t fsid = NextFsid();
    PoolHost host;
    PooldClient* poold0 = host.CreateAndJoin(fsid, 4, 0);
    JSFS_CHECK(poold0 != nullptr);
    PooldClient* poold1 = host.Join(fsid, 1);
    JSFS_CHECK(poold1 != nullptr);
    auto rank0 = jsfs::pool::CreatePoolBackend("mf");
    auto rank1 = jsfs::pool::CreatePoolBackend("mf");
    JSFS_CHECK(rank0->Join(MakeConfig(fsid, poold0)).IsOk());
    JSFS_CHECK(rank1->Join(MakeConfig(fsid, poold1)).IsOk());

    const uint32_t kSegs = 64;
    std::vector<uint64_t> src0(kSegs);
    std::vector<uint64_t> dst0(kSegs);
    std::vector<uint64_t> src1(kSegs);
    std::vector<uint64_t> dst1(kSegs);
    std::vector<uint64_t> sizes(kSegs, 128);
    for (uint32_t i = 0; i < kSegs; ++i) {
        src0[i] = HGva(0, i * 128ull).Value();
        dst0[i] = DGva(0, i * 128ull).Value();
        src1[i] = HGva(1, i * 128ull).Value();
        dst1[i] = DGva(1, i * 128ull).Value();
    }

    std::vector<uint8_t> pattern0(static_cast<size_t>(kSegs) * 128);
    for (size_t i = 0; i < pattern0.size(); ++i) {
        pattern0[i] = static_cast<uint8_t>(i & 0xFF);
    }
    JSFS_CHECK(rank0->WriteRange(HGva(0, 0), pattern0.data(), pattern0.size()).IsOk());
    std::vector<uint8_t> pattern1(static_cast<size_t>(kSegs) * 128);
    for (size_t i = 0; i < pattern1.size(); ++i) {
        pattern1[i] = static_cast<uint8_t>((i * 3) & 0xFF);
    }
    JSFS_CHECK(rank1->WriteRange(HGva(1, 0), pattern1.data(), pattern1.size()).IsOk());

    DeviceBatchDesc batch0;
    batch0.sources = src0.data();
    batch0.destinations = dst0.data();
    batch0.data_sizes = sizes.data();
    batch0.batch_size = kSegs;
    JSFS_CHECK(rank0->DeviceBatchCopy(batch0, nullptr).IsOk());

    DeviceBatchDesc batch1;
    batch1.sources = src1.data();
    batch1.destinations = dst1.data();
    batch1.data_sizes = sizes.data();
    batch1.batch_size = kSegs;
    JSFS_CHECK(rank1->DeviceBatchCopy(batch1, nullptr).IsOk());

    auto* mf0 = static_cast<MfPoolBackend*>(rank0.get());
    auto* mf1 = static_cast<MfPoolBackend*>(rank1.get());
    BatchTicket t0;
    BatchTicket t1;
    JSFS_CHECK(mf0->QueryLastTicket(&t0).IsOk());
    JSFS_CHECK(mf1->QueryLastTicket(&t1).IsOk());
    JSFS_CHECK_EQ(t0.batch_id, 1ull);
    JSFS_CHECK_EQ(t1.batch_id, 1ull);
    JSFS_CHECK_EQ(t0.segs_done, kSegs);
    JSFS_CHECK_EQ(t1.segs_done, kSegs);

    rank0->Shutdown();
    rank1->Shutdown();
}

JSFS_TEST(mf_ticket_ring_eviction)
{
    const uint64_t fsid = NextFsid();
    PoolHost host;
    PooldClient* poold0 = host.CreateAndJoin(fsid, 4, 0);
    JSFS_CHECK(poold0 != nullptr);
    auto backend = jsfs::pool::CreatePoolBackend("mf");
    JSFS_CHECK(backend->Join(MakeConfig(fsid, poold0)).IsOk());

    std::vector<uint64_t> src = {HGva(0, 0).Value()};
    std::vector<uint64_t> dst = {DGva(0, 0).Value()};
    std::vector<uint64_t> sizes = {64};
    DeviceBatchDesc batch;
    batch.sources = src.data();
    batch.destinations = dst.data();
    batch.data_sizes = sizes.data();
    batch.batch_size = 1;

    auto* mf = static_cast<MfPoolBackend*>(backend.get());
    for (uint32_t i = 0; i < jsfs::pool::kEngineTicketSlots + 8; ++i) {
        JSFS_CHECK(backend->DeviceBatchCopy(batch, nullptr).IsOk());
    }

    BatchTicket early;
    JSFS_CHECK(mf->QueryTicket(1, &early).IsError());
    JSFS_CHECK(mf->QueryTicket(8, &early).IsError());

    BatchTicket last;
    JSFS_CHECK(mf->QueryLastTicket(&last).IsOk());
    JSFS_CHECK_EQ(last.batch_id,
                  static_cast<uint64_t>(jsfs::pool::kEngineTicketSlots + 8));
    JSFS_CHECK(mf->QueryTicket(jsfs::pool::kEngineTicketSlots + 8, &last).IsOk());

    EngineCounters c = mf->counters();
    JSFS_CHECK_EQ(c.batches, jsfs::pool::kEngineTicketSlots + 8ull);

    backend->Shutdown();
}

int main(int argc, char** argv)
{
    const char* fatbin = std::getenv("JSFS_MF_FATBIN");
    const char* device_id = std::getenv("JSFS_DEVICE_ID");
    if (fatbin == nullptr || fatbin[0] == '\0' || device_id == nullptr ||
        device_id[0] == '\0') {
        std::printf("SKIP test_mf_pool requires JSFS_MF_FATBIN and JSFS_DEVICE_ID\n");
        return 77;
    }
    bool digits = true;
    for (const char* p = device_id; *p != '\0'; ++p) {
        if (*p < '0' || *p > '9') {
            digits = false;
        }
    }
    if (!digits || ::access(fatbin, F_OK) != 0) {
        std::printf("SKIP test_mf_pool requires existing fatbin and numeric device id\n");
        return 77;
    }
    return ::jsfs_test::RunAll(argc, argv);
}
