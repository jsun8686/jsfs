#include "jsfs_test.h"

#include <unistd.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "pool_registry.h"

namespace {

constexpr uint64_t k2M = 2ull * 1024 * 1024;
constexpr uint64_t kDram = 64ull * 1024 * 1024;
constexpr uint64_t kHbm = 32ull * 1024 * 1024;

uint64_t NextFsid()
{
    static uint64_t counter = 0;
    return (static_cast<uint64_t>(::getpid()) << 32) | (0x9000000ull + (++counter));
}

}  // namespace

JSFS_TEST(mf_device_wheel_unavailable)
{
    ::setenv("JSFS_MF_DEVICE", "1", 1);
    ::setenv("JSFS_MF_FATBIN", "/nonexistent/mf_kernel.bin", 1);
    ::setenv("JSFS_RT_LIB", "/nonexistent/libascendcl.so", 1);
    ::setenv("JSFS_HCOMM_LIB", "/nonexistent/libhcomm.so", 1);

    auto backend = jsfs::pool::CreatePoolBackend("mf");
    JSFS_CHECK(backend != nullptr);
    jsfs::pool::PoolConfig config;
    config.fsid = NextFsid();
    config.world_size = 4;
    config.rank_id = 0;
    config.max_dram_size = kDram;
    config.max_hbm_size = kHbm;
    const jsfs::Status s = backend->Join(config);
    JSFS_CHECK_EQ(s.code(), jsfs::Code::Enodev);

    ::unsetenv("JSFS_MF_DEVICE");
    ::unsetenv("JSFS_MF_FATBIN");
    ::unsetenv("JSFS_RT_LIB");
    ::unsetenv("JSFS_HCOMM_LIB");
}

JSFS_TEST(mf_device_mode_requires_fatbin)
{
    ::setenv("JSFS_MF_DEVICE", "1", 1);
    ::setenv("JSFS_RT_LIB", "/nonexistent/libascendcl.so", 1);
    ::setenv("JSFS_HCOMM_LIB", "/nonexistent/libhcomm.so", 1);
    ::unsetenv("JSFS_MF_FATBIN");

    auto backend = jsfs::pool::CreatePoolBackend("mf");
    JSFS_CHECK(backend != nullptr);
    jsfs::pool::PoolConfig config;
    config.fsid = NextFsid();
    config.world_size = 4;
    config.rank_id = 0;
    config.max_dram_size = kDram;
    config.max_hbm_size = kHbm;
    const jsfs::Status s = backend->Join(config);
    JSFS_CHECK_EQ(s.code(), jsfs::Code::Einval);

    ::unsetenv("JSFS_MF_DEVICE");
    ::unsetenv("JSFS_RT_LIB");
    ::unsetenv("JSFS_HCOMM_LIB");
}

JSFS_TEST(mf_device_mode_off_keeps_host_wheel)
{
    ::unsetenv("JSFS_MF_DEVICE");

    auto backend = jsfs::pool::CreatePoolBackend("mf");
    JSFS_CHECK(backend != nullptr);
    jsfs::pool::PoolConfig config;
    config.fsid = NextFsid();
    config.world_size = 4;
    config.rank_id = 0;
    config.max_dram_size = kDram;
    config.max_hbm_size = kHbm;
    JSFS_CHECK(backend->Join(config).IsOk());

    jsfs::pool::GvaInfo info;
    JSFS_CHECK(backend->Allocate(k2M, jsfs::pool::Media::DEVICE, &info).IsOk());
    jsfs::pool::LocalView view;
    JSFS_CHECK(backend->GvaToLocalPtr(info.gva, &view).IsOk());
    std::memset(view.ptr, 0x5A, 64);
    JSFS_CHECK(static_cast<const uint8_t*>(view.ptr)[0] == 0x5A);

    std::vector<uint64_t> src = {0};
    std::vector<uint64_t> dst = {info.gva.Value()};
    std::vector<uint64_t> sizes = {64};
    jsfs::pool::DeviceBatchDesc batch;
    batch.sources = src.data();
    batch.destinations = dst.data();
    batch.data_sizes = sizes.data();
    batch.batch_size = 1;
    JSFS_CHECK(backend->DeviceBatchCopy(batch, nullptr).IsOk());
    JSFS_CHECK(static_cast<const uint8_t*>(view.ptr)[0] == 0);

    backend->Shutdown();
}

JSFS_TEST_MAIN()
