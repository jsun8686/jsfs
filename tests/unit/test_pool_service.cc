#include "jsfs_test.h"

#include <chrono>
#include <thread>
#include <unistd.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "poold_client.h"
#include "pool_registry.h"
#include "pool_server.h"

namespace {

using jsfs::Code;
using jsfs::Status;
using jsfs::pool::Media;
using jsfs::pool::PooldClient;
using jsfs::pool::PoolServer;

constexpr uint64_t kFsid = 0x1234ABCDull;
constexpr uint64_t k2M = 2ull * 1024 * 1024;

JSFS_TEST(PooldRegistryBackends)
{
    JSFS_CHECK(jsfs::pool::CreatePoolBackend("mf") != nullptr);
    JSFS_CHECK(jsfs::pool::CreatePoolBackend("simu") != nullptr);
    JSFS_CHECK(jsfs::pool::CreatePoolBackend("unknown_backend") == nullptr);
}

JSFS_TEST(PooldCreateAndJoin)
{
    PoolServer server;
    JSFS_CHECK(server.Start("127.0.0.1", 0).IsOk());

    PooldClient client;
    JSFS_CHECK(client.Connect("127.0.0.1", server.port()).IsOk());

    Status s = client.Create(kFsid, 4, 512ull * 1024 * 1024, 256ull * 1024 * 1024);
    JSFS_CHECK(s.IsOk());

    s = client.Create(kFsid, 4, 512ull * 1024 * 1024, 256ull * 1024 * 1024);
    JSFS_CHECK(s.IsError());
    JSFS_CHECK(s.code() == Code::Eexists);

    s = client.Join(kFsid, 0xFFFFFFFFu, 60000);
    JSFS_CHECK(s.IsOk());
    JSFS_CHECK(client.session_id() != 0);
    JSFS_CHECK(client.rank() < 4);
    JSFS_CHECK(client.world() == 4);
    JSFS_CHECK(client.max_dram() == 512ull * 1024 * 1024);
    JSFS_CHECK(client.max_hbm() == 256ull * 1024 * 1024);

    JSFS_CHECK(client.Leave().IsOk());
    client.Close();
    server.Stop();
}

JSFS_TEST(PooldJoinNoent)
{
    PoolServer server;
    JSFS_CHECK(server.Start("127.0.0.1", 0).IsOk());

    PooldClient client;
    JSFS_CHECK(client.Connect("127.0.0.1", server.port()).IsOk());

    const Status s = client.Join(0x9999, 0xFFFFFFFFu, 60000);
    JSFS_CHECK(s.IsError());
    JSFS_CHECK(s.code() == Code::Enoent);

    client.Close();
    server.Stop();
}

JSFS_TEST(PooldRankExclusiveAndAutoAssign)
{
    PoolServer server;
    JSFS_CHECK(server.Start("127.0.0.1", 0).IsOk());

    PooldClient a;
    JSFS_CHECK(a.Connect("127.0.0.1", server.port()).IsOk());
    JSFS_CHECK(a.Create(kFsid, 2, 256ull * 1024 * 1024, 0).IsOk());
    JSFS_CHECK(a.Join(kFsid, 0, 60000).IsOk());
    JSFS_CHECK_EQ(a.rank(), 0u);

    PooldClient b;
    JSFS_CHECK(b.Connect("127.0.0.1", server.port()).IsOk());
    Status s = b.Join(kFsid, 0, 60000);
    JSFS_CHECK(s.IsError());
    JSFS_CHECK(s.code() == Code::Ebusy);

    JSFS_CHECK(b.Join(kFsid, 0xFFFFFFFFu, 60000).IsOk());
    JSFS_CHECK_EQ(b.rank(), 1u);

    PooldClient c;
    JSFS_CHECK(c.Connect("127.0.0.1", server.port()).IsOk());
    s = c.Join(kFsid, 0xFFFFFFFFu, 60000);
    JSFS_CHECK(s.IsError());
    JSFS_CHECK(s.code() == Code::Ebusy);

    JSFS_CHECK(a.Leave().IsOk());
    a.Close();

    PooldClient d;
    JSFS_CHECK(d.Connect("127.0.0.1", server.port()).IsOk());
    JSFS_CHECK(d.Join(kFsid, 0, 60000).IsOk());
    JSFS_CHECK_EQ(d.rank(), 0u);

    d.Leave();
    d.Close();
    b.Leave();
    b.Close();
    c.Close();
    server.Stop();
}

JSFS_TEST(PooldAllocGvaAndCapacity)
{
    PoolServer server;
    JSFS_CHECK(server.Start("127.0.0.1", 0).IsOk());

    PooldClient client;
    JSFS_CHECK(client.Connect("127.0.0.1", server.port()).IsOk());
    JSFS_CHECK(client.Create(kFsid, 4, 2 * k2M, k2M).IsOk());
    JSFS_CHECK(client.Join(kFsid, 2, 60000).IsOk());

    jsfs::pool::GvaInfo host_a;
    Status s = client.Alloc(Media::HOST, k2M, &host_a);
    JSFS_CHECK(s.IsOk());
    JSFS_CHECK_EQ(host_a.owner_rank, 2u);
    JSFS_CHECK_EQ(host_a.gva.Value(), 0x280000000000ull + 2ull * 2 * k2M);

    jsfs::pool::GvaInfo host_b;
    s = client.Alloc(Media::HOST, k2M, &host_b);
    JSFS_CHECK(s.IsOk());
    JSFS_CHECK_EQ(host_b.gva.Value(), host_a.gva.Value() + k2M);

    s = client.Alloc(Media::HOST, k2M, &host_b);
    JSFS_CHECK(s.IsError());
    JSFS_CHECK(s.code() == Code::Enospc);

    jsfs::pool::GvaInfo dev;
    s = client.Alloc(Media::DEVICE, k2M, &dev);
    JSFS_CHECK(s.IsOk());
    JSFS_CHECK_EQ(dev.gva.Value(), 0x100000000000ull + 2ull * k2M);

    s = client.Alloc(Media::DEVICE, k2M, &dev);
    JSFS_CHECK(s.IsError());
    JSFS_CHECK(s.code() == Code::Enospc);

    jsfs::pool::GvaInfo bad;
    s = client.Alloc(Media::HOST, 4096, &bad);
    JSFS_CHECK(s.IsError());
    JSFS_CHECK(s.code() == Code::Einval);

    client.Leave();
    client.Close();
    server.Stop();
}

JSFS_TEST(PooldSessionExpiryReleasesRank)
{
    PoolServer server;
    JSFS_CHECK(server.Start("127.0.0.1", 0).IsOk());

    PooldClient a;
    JSFS_CHECK(a.Connect("127.0.0.1", server.port()).IsOk());
    JSFS_CHECK(a.Create(kFsid, 1, 256ull * 1024 * 1024, 0).IsOk());
    JSFS_CHECK(a.Join(kFsid, 0, 200).IsOk());

    PooldClient b;
    JSFS_CHECK(b.Connect("127.0.0.1", server.port()).IsOk());
    Status s = b.Join(kFsid, 0, 60000);
    JSFS_CHECK(s.IsError());
    JSFS_CHECK(s.code() == Code::Ebusy);

    a.Close();
    usleep(600000);

    JSFS_CHECK(b.Join(kFsid, 0, 60000).IsOk());
    JSFS_CHECK_EQ(b.rank(), 0u);

    b.Leave();
    b.Close();
    server.Stop();
}

JSFS_TEST(PooldRenewKeepsSession)
{
    PoolServer server;
    JSFS_CHECK(server.Start("127.0.0.1", 0).IsOk());

    PooldClient a;
    JSFS_CHECK(a.Connect("127.0.0.1", server.port()).IsOk());
    JSFS_CHECK(a.Create(kFsid, 1, 256ull * 1024 * 1024, 0).IsOk());
    JSFS_CHECK(a.Join(kFsid, 0, 300).IsOk());

    for (int i = 0; i < 6; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        jsfs::pool::GvaInfo info;
        const Status s = a.Alloc(Media::HOST, k2M, &info);
        JSFS_CHECK(s.IsOk());
    }

    a.Leave();
    a.Close();
    server.Stop();
}

JSFS_TEST(PooldLeaveThenStale)
{
    PoolServer server;
    JSFS_CHECK(server.Start("127.0.0.1", 0).IsOk());

    PooldClient client;
    JSFS_CHECK(client.Connect("127.0.0.1", server.port()).IsOk());
    JSFS_CHECK(client.Create(kFsid, 1, 256ull * 1024 * 1024, 0).IsOk());
    JSFS_CHECK(client.Join(kFsid, 0, 60000).IsOk());
    JSFS_CHECK(client.Leave().IsOk());

    jsfs::pool::GvaInfo info;
    const Status s = client.Alloc(Media::HOST, k2M, &info);
    JSFS_CHECK(s.IsError());
    JSFS_CHECK(s.code() == Code::Enodev);

    client.Close();
    server.Stop();
}

}  // namespace

JSFS_TEST(PooldLinkRegistersMember)
{
    PoolServer server;
    JSFS_CHECK(server.Start("127.0.0.1", 0).IsOk());

    PooldClient client;
    JSFS_CHECK(client.Connect("127.0.0.1", server.port()).IsOk());
    JSFS_CHECK(client.Create(kFsid, 4, 256ull * 1024 * 1024, 0).IsOk());
    JSFS_CHECK(client.Join(kFsid, 1, 60000).IsOk());

    std::vector<uint8_t> eid(32, 0x5A);
    uint32_t far_device = 1;
    std::vector<uint8_t> desc;
    Status s = client.Link(3, eid, &far_device, &desc);
    JSFS_CHECK(s.IsOk());
    JSFS_CHECK_EQ(far_device, 0u);
    JSFS_CHECK(desc.empty());

    s = client.Link(3, std::vector<uint8_t>(16, 0), &far_device, &desc);
    JSFS_CHECK_EQ(s.code(), Code::Einval);

    client.Leave();
    client.Close();
    server.Stop();
}

JSFS_TEST_MAIN()
