#include "jsfs_test.h"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "mesh.h"

namespace {

using jsfs::Status;
using jsfs::control::MeshNode;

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

struct MeshSignal {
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

JSFS_TEST(MeshTwoNodePubSub)
{
    MeshNode a;
    MeshNode b;
    JSFS_CHECK(a.Start(0).IsOk());
    JSFS_CHECK(b.Start(0).IsOk());
    JSFS_CHECK(a.port() != 0);
    JSFS_CHECK(b.port() != 0);
    JSFS_CHECK(a.port() != b.port());

    JSFS_CHECK(b.ConnectPeer("127.0.0.1", a.port()).IsOk());

    MeshSignal signal_b;
    MeshSignal signal_a;
    JSFS_CHECK(b.Subscribe("m/", [&signal_b](const std::string& k, const std::string& v) {
        signal_b.Push(k, v);
    }).IsOk());
    JSFS_CHECK(a.Subscribe("m/", [&signal_a](const std::string& k, const std::string& v) {
        signal_a.Push(k, v);
    }).IsOk());

    JSFS_CHECK(a.Publish("m/1", "hello").IsOk());
    JSFS_CHECK(WaitUntil([&signal_b] { return signal_b.Has("m/1", "hello"); }, 2000));

    JSFS_CHECK(b.Publish("m/2", "reply").IsOk());
    JSFS_CHECK(WaitUntil([&signal_a] { return signal_a.Has("m/2", "reply"); }, 2000));

    JSFS_CHECK(a.Publish("other/x", "no").IsOk());
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    JSFS_CHECK(!signal_b.Has("other/x", "no"));

    b.Stop();
    a.Stop();
}

JSFS_TEST(MeshPublishNoPeers)
{
    MeshNode a;
    JSFS_CHECK(a.Start(0).IsOk());
    JSFS_CHECK(a.Publish("m/1", "solo").IsOk());
    a.Stop();
}

}  // namespace

JSFS_TEST_MAIN()