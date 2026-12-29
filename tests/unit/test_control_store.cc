#include "jsfs_test.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "control_store.h"
#include "store_client.h"
#include "store_service.h"

namespace {

using jsfs::Code;
using jsfs::Status;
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

struct WatchSignal {
    std::mutex mutex;
    std::condition_variable cv;
    std::vector<std::pair<std::string, std::string>> events;

    void Push(const std::string& key, const std::string& value)
    {
        std::lock_guard<std::mutex> guard(mutex);
        events.emplace_back(key, value);
        cv.notify_all();
    }

    bool Has(const std::string& key, const std::string& value)
    {
        std::lock_guard<std::mutex> guard(mutex);
        for (const auto& item : events) {
            if (item.first == key && item.second == value) {
                return true;
            }
        }
        return false;
    }
};

JSFS_TEST(StoreSetGetDelete)
{
    StoreService service;
    JSFS_CHECK(service.Start("127.0.0.1", 0).IsOk());
    StoreClient client;
    JSFS_CHECK(client.Connect("127.0.0.1", service.port()).IsOk());

    std::string value;
    JSFS_CHECK(client.Get("alpha", &value).IsError());
    JSFS_CHECK(client.Get("alpha", &value).code() == Code::Enoent);

    JSFS_CHECK(client.Set("alpha", "one").IsOk());
    JSFS_CHECK(client.Get("alpha", &value).IsOk());
    JSFS_CHECK_EQ(value, std::string("one"));

    JSFS_CHECK(client.Set("alpha", "two").IsOk());
    JSFS_CHECK(client.Get("alpha", &value).IsOk());
    JSFS_CHECK_EQ(value, std::string("two"));

    client.Close();
    service.Stop();
}

JSFS_TEST(StoreCasSemantics)
{
    StoreService service;
    JSFS_CHECK(service.Start("127.0.0.1", 0).IsOk());
    StoreClient client;
    JSFS_CHECK(client.Connect("127.0.0.1", service.port()).IsOk());

    Status s = client.Cas("k", "expect", "v");
    JSFS_CHECK(s.IsError());
    JSFS_CHECK(s.code() == Code::Estale);

    JSFS_CHECK(client.Cas("k", "", "v1").IsOk());
    std::string value;
    JSFS_CHECK(client.Get("k", &value).IsOk());
    JSFS_CHECK_EQ(value, std::string("v1"));

    s = client.Cas("k", "wrong", "v2");
    JSFS_CHECK(s.IsError());
    JSFS_CHECK(s.code() == Code::Estale);

    JSFS_CHECK(client.Cas("k", "v1", "v2").IsOk());
    JSFS_CHECK(client.Get("k", &value).IsOk());
    JSFS_CHECK_EQ(value, std::string("v2"));

    JSFS_CHECK(client.Cas("k", "v2", "").IsOk());
    JSFS_CHECK(client.Get("k", &value).IsError());

    client.Close();
    service.Stop();
}

JSFS_TEST(StoreLeaseLifecycle)
{
    StoreService service;
    JSFS_CHECK(service.Start("127.0.0.1", 0).IsOk());
    StoreClient client;
    JSFS_CHECK(client.Connect("127.0.0.1", service.port()).IsOk());

    uint64_t token1 = 0;
    JSFS_CHECK(client.Lease("res", 5000, &token1).IsOk());
    JSFS_CHECK(token1 > 0);

    uint64_t token2 = 0;
    Status s = client.Lease("res", 5000, &token2);
    JSFS_CHECK(s.IsError());
    JSFS_CHECK(s.code() == Code::Ebusy);

    JSFS_CHECK(client.Renew("res", token1, 5000).IsOk());

    uint64_t bad_token = token1 + 100;
    s = client.Renew("res", bad_token, 5000);
    JSFS_CHECK(s.IsError());
    JSFS_CHECK(s.code() == Code::Estale);

    s = client.Release("res", bad_token);
    JSFS_CHECK(s.IsError());
    JSFS_CHECK(s.code() == Code::Estale);

    JSFS_CHECK(client.Release("res", token1).IsOk());
    s = client.Release("res", token1);
    JSFS_CHECK(s.IsError());
    JSFS_CHECK(s.code() == Code::Enoent);

    uint64_t token3 = 0;
    JSFS_CHECK(client.Lease("res", 5000, &token3).IsOk());
    JSFS_CHECK(token3 > token1);

    client.Close();
    service.Stop();
}

JSFS_TEST(StoreLeaseExpiryFencing)
{
    StoreService service;
    JSFS_CHECK(service.Start("127.0.0.1", 0).IsOk());
    StoreClient client;
    JSFS_CHECK(client.Connect("127.0.0.1", service.port()).IsOk());

    uint64_t token1 = 0;
    JSFS_CHECK(client.Lease("res", 200, &token1).IsOk());

    std::string value;
    JSFS_CHECK(client.Get("res", &value).IsOk());
    JSFS_CHECK(value.empty());

    const bool gone = WaitUntil([&client] {
        std::string v;
        return client.Get("res", &v).code() == Code::Enoent;
    }, 1000);
    JSFS_CHECK(gone);

    uint64_t token2 = 0;
    JSFS_CHECK(client.Lease("res", 5000, &token2).IsOk());
    JSFS_CHECK(token2 > token1);

    client.Close();
    service.Stop();
}

JSFS_TEST(StoreWatchPush)
{
    StoreService service;
    JSFS_CHECK(service.Start("127.0.0.1", 0).IsOk());
    StoreClient client;
    JSFS_CHECK(client.Connect("127.0.0.1", service.port()).IsOk());

    WatchSignal signal;
    JSFS_CHECK(client.Watch("dir/",
                            [&signal](const std::string& k, const std::string& v) {
                                signal.Push(k, v);
                            }).IsOk());

    JSFS_CHECK(client.Set("dir/a", "1").IsOk());
    JSFS_CHECK(WaitUntil([&signal] { return signal.Has("dir/a", "1"); }, 2000));

    JSFS_CHECK(client.Set("other/b", "2").IsOk());
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    JSFS_CHECK(!signal.Has("other/b", "2"));

    JSFS_CHECK(client.Cas("dir/a", "1", "").IsOk());
    JSFS_CHECK(WaitUntil([&signal] { return signal.Has("dir/a", std::string()); }, 2000));

    client.Close();
    service.Stop();
}

JSFS_TEST(StoreScan)
{
    StoreService service;
    JSFS_CHECK(service.Start("127.0.0.1", 0).IsOk());
    StoreClient client;
    JSFS_CHECK(client.Connect("127.0.0.1", service.port()).IsOk());

    JSFS_CHECK(client.Set("sc/1", "a").IsOk());
    JSFS_CHECK(client.Set("sc/2", "b").IsOk());
    JSFS_CHECK(client.Set("zz/3", "c").IsOk());

    std::vector<std::pair<std::string, std::string>> items;
    JSFS_CHECK(client.Scan("sc/", &items).IsOk());
    JSFS_CHECK_EQ(items.size(), static_cast<size_t>(2));

    std::sort(items.begin(), items.end());
    JSFS_CHECK_EQ(items[0].first, std::string("sc/1"));
    JSFS_CHECK_EQ(items[0].second, std::string("a"));
    JSFS_CHECK_EQ(items[1].first, std::string("sc/2"));
    JSFS_CHECK_EQ(items[1].second, std::string("b"));

    client.Close();
    service.Stop();
}

JSFS_TEST(StorePingAndTimeout)
{
    StoreService service;
    JSFS_CHECK(service.Start("127.0.0.1", 0).IsOk());
    StoreClient client;
    JSFS_CHECK(client.Connect("127.0.0.1", service.port()).IsOk());
    JSFS_CHECK(client.Ping().IsOk());

    client.set_rpc_timeout_ms(200);
    service.Stop();
    const Status s = client.Set("x", "y");
    JSFS_CHECK(s.IsError());

    client.Close();
}

}  // namespace

JSFS_TEST_MAIN()