#include "jsfs_test.h"

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "lock.h"
#include "store_client.h"
#include "store_service.h"

namespace {

using jsfs::Code;
using jsfs::Status;
using jsfs::control::LockHandle;
using jsfs::control::LockMode;
using jsfs::control::LockService;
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

JSFS_TEST(LockMutualExclusion)
{
    StoreService service;
    JSFS_CHECK(service.Start("127.0.0.1", 0).IsOk());
    StoreClient client;
    JSFS_CHECK(client.Connect("127.0.0.1", service.port()).IsOk());
    LockService locks(&client);

    std::unique_ptr<LockHandle> handle;
    JSFS_CHECK(locks.Acquire(0xF11, 42, LockMode::Excl, 5000, &handle).IsOk());
    JSFS_CHECK(handle->ino() == 42);
    JSFS_CHECK(handle->token() > 0);

    std::unique_ptr<LockHandle> second;
    Status s = locks.Acquire(0xF11, 42, LockMode::Excl, 5000, &second);
    JSFS_CHECK(s.IsError());
    JSFS_CHECK(s.code() == Code::Ebusy);
    JSFS_CHECK(second == nullptr);

    JSFS_CHECK(locks.Release(std::move(handle)).IsOk());

    JSFS_CHECK(locks.Acquire(0xF11, 42, LockMode::Excl, 5000, &handle).IsOk());
    JSFS_CHECK(locks.Release(std::move(handle)).IsOk());

    client.Close();
    service.Stop();
}

JSFS_TEST(LockSharedModeRejected)
{
    StoreService service;
    JSFS_CHECK(service.Start("127.0.0.1", 0).IsOk());
    StoreClient client;
    JSFS_CHECK(client.Connect("127.0.0.1", service.port()).IsOk());
    LockService locks(&client);

    std::unique_ptr<LockHandle> handle;
    const Status s = locks.Acquire(0xF11, 42, LockMode::Shared, 5000, &handle);
    JSFS_CHECK(s.IsError());
    JSFS_CHECK(s.code() == Code::Einval);

    client.Close();
    service.Stop();
}

JSFS_TEST(LockFencingTokenMonotonic)
{
    StoreService service;
    JSFS_CHECK(service.Start("127.0.0.1", 0).IsOk());
    StoreClient client;
    JSFS_CHECK(client.Connect("127.0.0.1", service.port()).IsOk());
    LockService locks(&client);

    std::unique_ptr<LockHandle> h1;
    JSFS_CHECK(locks.Acquire(0xF11, 7, LockMode::Excl, 5000, &h1).IsOk());
    const uint64_t token1 = h1->token();
    JSFS_CHECK(locks.Release(std::move(h1)).IsOk());

    std::unique_ptr<LockHandle> h2;
    JSFS_CHECK(locks.Acquire(0xF11, 7, LockMode::Excl, 5000, &h2).IsOk());
    JSFS_CHECK(h2->token() > token1);
    JSFS_CHECK(locks.Release(std::move(h2)).IsOk());

    client.Close();
    service.Stop();
}

JSFS_TEST(LockCrashLeaseExpiry)
{
    StoreService service;
    JSFS_CHECK(service.Start("127.0.0.1", 0).IsOk());
    StoreClient client1;
    JSFS_CHECK(client1.Connect("127.0.0.1", service.port()).IsOk());
    StoreClient client2;
    JSFS_CHECK(client2.Connect("127.0.0.1", service.port()).IsOk());

    LockService locks1(&client1);
    LockService locks2(&client2);

    std::unique_ptr<LockHandle> handle;
    JSFS_CHECK(locks1.Acquire(0xF11, 9, LockMode::Excl, 250, &handle).IsOk());
    handle.release();

    client1.Close();
    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    std::unique_ptr<LockHandle> recovered;
    const bool acquired = WaitUntil([&locks2, &recovered] {
        Status s = locks2.Acquire(0xF11, 9, LockMode::Excl, 5000, &recovered);
        return s.IsOk();
    }, 2000);
    JSFS_CHECK(acquired);
    if (recovered != nullptr) {
        JSFS_CHECK(locks2.Release(std::move(recovered)).IsOk());
    }

    client2.Close();
    service.Stop();
}

JSFS_TEST(LockRenewKeepsAlive)
{
    StoreService service;
    JSFS_CHECK(service.Start("127.0.0.1", 0).IsOk());
    StoreClient client1;
    JSFS_CHECK(client1.Connect("127.0.0.1", service.port()).IsOk());
    StoreClient client2;
    JSFS_CHECK(client2.Connect("127.0.0.1", service.port()).IsOk());

    LockService locks1(&client1);
    LockService locks2(&client2);

    std::unique_ptr<LockHandle> handle;
    JSFS_CHECK(locks1.Acquire(0xF11, 11, LockMode::Excl, 300, &handle).IsOk());

    std::unique_ptr<LockHandle> rival;
    for (int i = 0; i < 3; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(350));
        Status s = locks2.Acquire(0xF11, 11, LockMode::Excl, 300, &rival);
        JSFS_CHECK(s.IsError());
        JSFS_CHECK(s.code() == Code::Ebusy);
    }

    JSFS_CHECK(locks1.Release(std::move(handle)).IsOk());
    JSFS_CHECK(locks2.Acquire(0xF11, 11, LockMode::Excl, 300, &rival).IsOk());
    JSFS_CHECK(locks2.Release(std::move(rival)).IsOk());

    client1.Close();
    client2.Close();
    service.Stop();
}

}  // namespace

JSFS_TEST_MAIN()