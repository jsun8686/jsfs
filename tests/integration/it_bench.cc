#include "jsfs_test.h"

#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "pool_server.h"
#include "store_service.h"

#ifndef JSFS_MKFS_PATH
#define JSFS_MKFS_PATH "/nonexistent/jsfs_mkfs"
#endif

#ifndef JSFS_BENCH_PATH
#define JSFS_BENCH_PATH "/nonexistent/jsfs_bench"
#endif

namespace {

std::string FsidArg(uint64_t fsid)
{
    char buf[64];
    std::snprintf(buf, sizeof(buf), "0x%llx", static_cast<unsigned long long>(fsid));
    return buf;
}

}  // namespace

JSFS_TEST(bench_suites_run)
{
    if (access(JSFS_MKFS_PATH, X_OK) != 0 || access(JSFS_BENCH_PATH, X_OK) != 0) {
        std::printf("SKIP bench tools unavailable\n");
        std::exit(77);
    }

    jsfs::control::StoreService store;
    JSFS_CHECK(store.Start("127.0.0.1", 0).IsOk());
    char addr[32];
    std::snprintf(addr, sizeof(addr), "127.0.0.1:%u", static_cast<unsigned>(store.port()));
    const std::string store_addr = addr;
    jsfs::pool::PoolServer poold;
    JSFS_CHECK(poold.Start("127.0.0.1", 0).IsOk());
    std::snprintf(addr, sizeof(addr), "127.0.0.1:%u", static_cast<unsigned>(poold.port()));
    const std::string poold_addr = addr;

    const uint64_t fsid = (static_cast<uint64_t>(::getpid()) << 32) ^
                          static_cast<uint64_t>(::time(nullptr)) ^ 0xB3BCB3BCull;
    char command[512];
    std::snprintf(command, sizeof(command), "%s --fsid %s --world 4 --dram 536870912 "
                                             "--hbm 268435456 --store %s --poold %s >/dev/null",
                  JSFS_MKFS_PATH, FsidArg(fsid).c_str(), store_addr.c_str(),
                  poold_addr.c_str());
    JSFS_CHECK_EQ(std::system(command), 0);

    std::snprintf(command, sizeof(command), "%s --fsid %s --store %s --suite copy,meta "
                                             "--rounds 3 2>/dev/null",
                  JSFS_BENCH_PATH, FsidArg(fsid).c_str(), store_addr.c_str());
    FILE* pipe = ::popen(command, "r");
    JSFS_CHECK(pipe != nullptr);
    std::string output;
    char line[256];
    while (::fgets(line, sizeof(line), pipe) != nullptr) {
        output += line;
    }
    ::pclose(pipe);

    JSFS_CHECK(output.find("suite=copy") != std::string::npos);
    JSFS_CHECK(output.find("suite=meta") != std::string::npos);

    poold.Stop();
    store.Stop();

    char pool[128];
    std::snprintf(pool, sizeof(pool), "/dev/shm/jsfs_shm_%016llx",
                  static_cast<unsigned long long>(fsid));
    ::unlink(pool);
    char locator[128];
    std::snprintf(locator, sizeof(locator), "/dev/shm/jsfs_loc_%016llx",
                  static_cast<unsigned long long>(fsid));
    ::unlink(locator);
}

JSFS_TEST_MAIN()
