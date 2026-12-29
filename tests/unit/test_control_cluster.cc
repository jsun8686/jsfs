#include "jsfs_test.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "cluster.h"
#include "store_client.h"
#include "store_service.h"

namespace {

using jsfs::Code;
using jsfs::Status;
using jsfs::control::ClusterManager;
using jsfs::control::StoreClient;
using jsfs::control::StoreService;

bool WaitUntil(const std::function<bool()>& pred, uint64_t deadline_ms)
{
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(deadline_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        if (pred()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return pred();
}

JSFS_TEST(ClusterJoinMembers)
{
    StoreService service;
    JSFS_CHECK(service.Start("127.0.0.1", 0).IsOk());
    StoreClient client1;
    JSFS_CHECK(client1.Connect("127.0.0.1", service.port()).IsOk());
    StoreClient client2;
    JSFS_CHECK(client2.Connect("127.0.0.1", service.port()).IsOk());

    ClusterManager cluster1(&client1);
    ClusterManager cluster2(&client2);
    JSFS_CHECK(cluster1.Join("fs1", 1, "127.0.0.1:11001", 5000).IsOk());
    JSFS_CHECK(cluster2.Join("fs1", 2, "127.0.0.1:11002", 5000).IsOk());

    std::vector<jsfs::control::MemberInfo> members;
    JSFS_CHECK(cluster1.Members("fs1", &members).IsOk());
    JSFS_CHECK_EQ(members.size(), static_cast<size_t>(2));
    bool saw1 = false;
    bool saw2 = false;
    for (const auto& item : members) {
        if (item.rank == 1) {
            saw1 = true;
            JSFS_CHECK_EQ(item.endpoint, std::string("127.0.0.1:11001"));
        }
        if (item.rank == 2) {
            saw2 = true;
            JSFS_CHECK_EQ(item.endpoint, std::string("127.0.0.1:11002"));
        }
    }
    JSFS_CHECK(saw1);
    JSFS_CHECK(saw2);

    members.clear();
    StoreClient client3;
    JSFS_CHECK(client3.Connect("127.0.0.1", service.port()).IsOk());
    ClusterManager other(&client3);
    JSFS_CHECK(other.Members("fsX", &members).IsOk());
    JSFS_CHECK_EQ(members.size(), static_cast<size_t>(0));

    JSFS_CHECK(cluster1.Leave().IsOk());
    members.clear();
    JSFS_CHECK(cluster2.Members("fs1", &members).IsOk());
    JSFS_CHECK_EQ(members.size(), static_cast<size_t>(1));

    client1.Close();
    client2.Close();
    client3.Close();
    service.Stop();
}

JSFS_TEST(ClusterTtlEviction)
{
    StoreService service;
    JSFS_CHECK(service.Start("127.0.0.1", 0).IsOk());
    StoreClient client1;
    JSFS_CHECK(client1.Connect("127.0.0.1", service.port()).IsOk());
    StoreClient client2;
    JSFS_CHECK(client2.Connect("127.0.0.1", service.port()).IsOk());

    ClusterManager cluster1(&client1);
    ClusterManager cluster2(&client2);
    JSFS_CHECK(cluster1.Join("fs1", 1, "127.0.0.1:11001", 5000).IsOk());
    JSFS_CHECK(cluster2.Join("fs1", 2, "127.0.0.1:11002", 250).IsOk());

    std::vector<jsfs::control::MemberInfo> members;
    JSFS_CHECK(cluster1.Members("fs1", &members).IsOk());
    JSFS_CHECK_EQ(members.size(), static_cast<size_t>(2));

    client2.Close();

    members.clear();
    const bool evicted = WaitUntil([&cluster1, &members] {
        members.clear();
        if (cluster1.Members("fs1", &members).IsError()) {
            return false;
        }
        return members.size() == 1;
    }, 2000);
    JSFS_CHECK(evicted);

    client1.Close();
    service.Stop();
}

JSFS_TEST(ClusterLeaderElectAndTakeover)
{
    StoreService service;
    JSFS_CHECK(service.Start("127.0.0.1", 0).IsOk());
    StoreClient client1;
    JSFS_CHECK(client1.Connect("127.0.0.1", service.port()).IsOk());
    StoreClient client2;
    JSFS_CHECK(client2.Connect("127.0.0.1", service.port()).IsOk());

    ClusterManager cluster1(&client1);
    ClusterManager cluster2(&client2);

    std::atomic<bool> leader1(false);
    std::atomic<bool> leader2(false);
    std::atomic<int> events2(0);
    JSFS_CHECK(cluster1.ElectLeader("fs1", "root", 600,
                                    [&leader1](bool leader) { leader1.store(leader); }).IsOk());
    JSFS_CHECK(cluster2.ElectLeader("fs1", "root", 600, [&leader2, &events2](bool leader) {
        leader2.store(leader);
        events2.fetch_add(1);
    }).IsOk());

    JSFS_CHECK(WaitUntil([&leader1, &leader2] {
        return (leader1.load() || leader2.load()) && !(leader1.load() && leader2.load());
    }, 3000));

    cluster1.StopLeader();
    JSFS_CHECK(WaitUntil([&leader2] { return leader2.load(); }, 3000));
    JSFS_CHECK(events2.load() >= 1);

    client1.Close();
    client2.Close();
    service.Stop();
}

}  // namespace

JSFS_TEST_MAIN()