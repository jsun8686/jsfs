#include "jsfs_test.h"

#include <unistd.h>

#include <cstdint>
#include <cstdlib>

#include "pool_registry.h"

namespace {

constexpr uint64_t kDram = 64ull * 1024 * 1024;
constexpr uint64_t kHbm = 32ull * 1024 * 1024;

uint64_t NextFsid()
{
    static uint64_t counter = 0;
    return (static_cast<uint64_t>(::getpid()) << 32) | (0x9000000ull + (++counter));
}

jsfs::pool::PoolConfig MakeConfig()
{
    jsfs::pool::PoolConfig config;
    config.fsid = NextFsid();
    config.world_size = 4;
    config.rank_id = 0;
    config.max_dram_size = kDram;
    config.max_hbm_size = kHbm;
    return config;
}

}  // namespace

JSFS_TEST(mf_requires_device_id)
{
    ::unsetenv("JSFS_DEVICE_ID");
    ::unsetenv("JSFS_MF_FATBIN");

    auto backend = jsfs::pool::CreatePoolBackend("mf");
    JSFS_CHECK(backend != nullptr);
    const jsfs::Status s = backend->Join(MakeConfig());
    JSFS_CHECK_EQ(s.code(), jsfs::Code::Einval);
}

JSFS_TEST(mf_requires_fatbin)
{
    ::setenv("JSFS_DEVICE_ID", "0", 1);
    ::unsetenv("JSFS_MF_FATBIN");

    auto backend = jsfs::pool::CreatePoolBackend("mf");
    JSFS_CHECK(backend != nullptr);
    const jsfs::Status s = backend->Join(MakeConfig());
    JSFS_CHECK_EQ(s.code(), jsfs::Code::Einval);

    ::unsetenv("JSFS_DEVICE_ID");
}

JSFS_TEST(mf_device_libs_missing)
{
    ::setenv("JSFS_DEVICE_ID", "0", 1);
    ::setenv("JSFS_MF_FATBIN", "/nonexistent/mf_kernel.bin", 1);
    ::setenv("JSFS_RT_LIB", "/nonexistent/libascendcl.so", 1);
    ::setenv("JSFS_HCOMM_LIB", "/nonexistent/libhcomm.so", 1);

    auto backend = jsfs::pool::CreatePoolBackend("mf");
    JSFS_CHECK(backend != nullptr);
    const jsfs::Status s = backend->Join(MakeConfig());
    JSFS_CHECK_EQ(s.code(), jsfs::Code::Enodev);

    ::unsetenv("JSFS_DEVICE_ID");
    ::unsetenv("JSFS_MF_FATBIN");
    ::unsetenv("JSFS_RT_LIB");
    ::unsetenv("JSFS_HCOMM_LIB");
}

JSFS_TEST_MAIN()
