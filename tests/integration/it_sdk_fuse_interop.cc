#include "jsfs_test.h"

#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "cabi_internal.h"
#include "jsfs.h"
#include "pool_backend.h"
#include "pool_server.h"
#include "store_service.h"

#ifndef JSFS_DAEMON_PATH
#define JSFS_DAEMON_PATH "/nonexistent/jsfs_daemon"
#endif

#ifndef JSFS_MKFS_PATH
#define JSFS_MKFS_PATH "/nonexistent/jsfs_mkfs"
#endif

namespace {

constexpr unsigned long kFuseSuperMagic = 0x65735546ul;

std::string FsidArg(uint64_t fsid)
{
    char buf[64];
    std::snprintf(buf, sizeof(buf), "0x%llx", static_cast<unsigned long long>(fsid));
    return buf;
}

int RunCommand(const std::string& program, const std::vector<std::string>& args)
{
    std::string command = program;
    for (const std::string& arg : args) {
        command += " ";
        command += arg;
    }
    return std::system(command.c_str());
}

bool SpawnDaemon(uint64_t fsid, const std::string& store_addr, const std::string& mountpoint,
                 pid_t* out)
{
    const pid_t pid = fork();
    if (pid < 0) {
        return false;
    }
    if (pid == 0) {
        std::vector<char*> argv;
        argv.push_back(const_cast<char*>("jsfs_daemon"));
        argv.push_back(const_cast<char*>("--mount"));
        argv.push_back(const_cast<char*>(mountpoint.c_str()));
        argv.push_back(const_cast<char*>("--fsid"));
        argv.push_back(const_cast<char*>(FsidArg(fsid).c_str()));
        argv.push_back(const_cast<char*>("--store"));
        argv.push_back(const_cast<char*>(store_addr.c_str()));
        argv.push_back(const_cast<char*>("--neg-ttl-ms"));
        argv.push_back(const_cast<char*>("50"));
        argv.push_back(const_cast<char*>("--ttl-ms"));
        argv.push_back(const_cast<char*>("200"));
        argv.push_back(nullptr);
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDOUT_FILENO);
            close(devnull);
        }
        execv(JSFS_DAEMON_PATH, argv.data());
        _exit(127);
    }
    *out = pid;
    return true;
}

void StopDaemon(pid_t pid)
{
    if (pid <= 0) {
        return;
    }
    kill(pid, SIGTERM);
    int status = 0;
    waitpid(pid, &status, 0);
}

bool WaitMountReady(const std::string& mountpoint)
{
    for (int i = 0; i < 400; ++i) {
        struct statfs vfs = {};
        if (::statfs(mountpoint.c_str(), &vfs) == 0 &&
            static_cast<unsigned long>(vfs.f_type) == kFuseSuperMagic) {
            return true;
        }
        usleep(50000);
    }
    return false;
}

std::string Path(const std::string& mountpoint, const std::string& name)
{
    return mountpoint + "/" + name;
}

bool WriteFileAt(const std::string& path, uint64_t offset, const void* data, size_t size)
{
    int fd = open(path.c_str(), O_RDWR | O_CREAT, 0644);
    if (fd < 0) {
        return false;
    }
    const ssize_t n = pwrite(fd, data, size, static_cast<off_t>(offset));
    close(fd);
    return n == static_cast<ssize_t>(size);
}

bool ReadFileAt(const std::string& path, uint64_t offset, size_t size, std::string* out)
{
    int fd = open(path.c_str(), O_RDONLY);
    if (fd < 0) {
        return false;
    }
    std::vector<char> buf(size);
    const ssize_t n = pread(fd, buf.data(), size, static_cast<off_t>(offset));
    close(fd);
    out->assign(buf.data(), n > 0 ? static_cast<size_t>(n) : 0);
    return n >= 0;
}

std::vector<uint8_t> Pattern(uint64_t size, uint8_t seed)
{
    std::vector<uint8_t> data(static_cast<size_t>(size));
    for (size_t i = 0; i < data.size(); ++i) {
        data[i] = static_cast<uint8_t>((i * 31 + seed) & 0xFF);
    }
    return data;
}

}  // namespace

JSFS_TEST(sdk_fuse_interop)
{
    if (access("/dev/fuse", R_OK | W_OK) != 0) {
        std::printf("SKIP no /dev/fuse available\n");
        std::exit(77);
    }
    if (access(JSFS_MKFS_PATH, X_OK) != 0 || access(JSFS_DAEMON_PATH, X_OK) != 0) {
        std::printf("SKIP daemon tools unavailable\n");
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
                          static_cast<uint64_t>(::time(nullptr));
    const uint64_t kHbm = 256ull * 1024 * 1024;
    char base[128];
    std::snprintf(base, sizeof(base), "/tmp/jsfs_it2_%d", static_cast<int>(::getpid()));
    const std::string m0 = std::string(base) + "_m0";
    ::mkdir(m0.c_str(), 0755);

    JSFS_CHECK_EQ(RunCommand(JSFS_MKFS_PATH,
                             {"--fsid", FsidArg(fsid), "--world", "4", "--dram", "536870912",
                              "--hbm", std::to_string(kHbm), "--store", store_addr,
                              "--poold", poold_addr}),
                  0);

    pid_t daemon_pid = -1;
    JSFS_CHECK(SpawnDaemon(fsid, store_addr, m0, &daemon_pid));
    JSFS_CHECK(WaitMountReady(m0));

    jsfs_config_t cfg;
    std::memset(&cfg, 0, sizeof(cfg));
    cfg.struct_size = sizeof(jsfs_config_t);
    cfg.abi_version = JSFS_ABI_VERSION;
    cfg.fsid = fsid;
    std::snprintf(cfg.store_url, sizeof(cfg.store_url), "%s", store_addr.c_str());
    JSFS_CHECK_EQ(jsfs_init(&cfg), JSFS_OK);
    auto* session = jsfs::client::CabiSession();
    JSFS_CHECK(session != nullptr);

    {
        const uint64_t kOffset = 4096;
        const uint64_t kLen = 3ull * 1024 * 1024 + 12345;
        const std::vector<uint8_t> pattern = Pattern(kLen, 5);
        JSFS_CHECK(WriteFileAt(Path(m0, "fuse.bin"), kOffset, pattern.data(), pattern.size()));

        jsfs_file_t* file = nullptr;
        JSFS_CHECK_EQ(jsfs_open("/fuse.bin", JSFS_OPEN_READ, nullptr, &file), JSFS_OK);

        const uint64_t kRead = kOffset + kLen;
        uint64_t dva = 0;
        JSFS_CHECK(session->AllocDeviceBuffer(kRead, &dva).IsOk());
        jsfs_io_seg_t seg{};
        seg.file_offset = 0;
        seg.local_dva = dva;
        seg.size = kRead;
        jsfs_io_batch_t batch{};
        batch.segs = &seg;
        batch.count = 1;
        JSFS_CHECK_EQ(jsfs_submit(file, &batch, nullptr), JSFS_OK);

        jsfs::pool::LocalView view;
        JSFS_CHECK(session->backend()->GvaToLocalPtr(jsfs::Gva::From(dva), &view).IsOk());
        const uint8_t* bytes = static_cast<const uint8_t*>(view.ptr);
        bool hole_zero = true;
        for (uint64_t i = 0; i < kOffset; ++i) {
            if (bytes[i] != 0) {
                hole_zero = false;
            }
        }
        JSFS_CHECK(hole_zero);
        JSFS_CHECK(std::memcmp(bytes + kOffset, pattern.data(), pattern.size()) == 0);
        JSFS_CHECK_EQ(jsfs_close(file, 0), JSFS_OK);
    }

    {
        int fd = open(Path(m0, "sdk_out.bin").c_str(), O_CREAT | O_WRONLY, 0644);
        JSFS_CHECK(fd >= 0);
        close(fd);

        jsfs_file_t* file = nullptr;
        JSFS_CHECK_EQ(jsfs_open("/sdk_out.bin", JSFS_OPEN_READ | JSFS_OPEN_WRITE, nullptr, &file),
                      JSFS_OK);

        const uint64_t kWrite = 1024 * 1024 + 777;
        uint64_t dva = 0;
        JSFS_CHECK(session->AllocDeviceBuffer(kWrite, &dva).IsOk());
        jsfs::pool::LocalView view;
        JSFS_CHECK(session->backend()->GvaToLocalPtr(jsfs::Gva::From(dva), &view).IsOk());
        const std::vector<uint8_t> pattern = Pattern(kWrite, 13);
        std::memcpy(view.ptr, pattern.data(), pattern.size());

        JSFS_CHECK_EQ(jsfs_prepare_write(file, 0, kWrite), JSFS_OK);
        jsfs_io_seg_t seg{};
        seg.file_offset = 0;
        seg.local_dva = dva;
        seg.size = kWrite;
        seg.is_write = 1;
        jsfs_io_batch_t batch{};
        batch.segs = &seg;
        batch.count = 1;
        JSFS_CHECK_EQ(jsfs_submit(file, &batch, nullptr), JSFS_OK);
        JSFS_CHECK_EQ(jsfs_commit(file, 0), JSFS_OK);
        JSFS_CHECK_EQ(jsfs_close(file, 0), JSFS_OK);

        usleep(400000);
        struct stat st = {};
        JSFS_CHECK(::stat(Path(m0, "sdk_out.bin").c_str(), &st) == 0);
        JSFS_CHECK_EQ(st.st_size, kWrite);
        std::string content;
        JSFS_CHECK(ReadFileAt(Path(m0, "sdk_out.bin"), 0, kWrite, &content));
        JSFS_CHECK(std::memcmp(content.data(), pattern.data(), pattern.size()) == 0);
    }

    {
        const uint64_t kFirst = 100000;
        const uint64_t kExtra = 50000;
        const std::vector<uint8_t> extra = Pattern(kExtra, 21);
        JSFS_CHECK(
            WriteFileAt(Path(m0, "fuse.bin"), kFirst, extra.data(), extra.size()));

        jsfs_file_t* file = nullptr;
        JSFS_CHECK_EQ(jsfs_open("/fuse.bin", JSFS_OPEN_READ, nullptr, &file), JSFS_OK);

        uint64_t dva = 0;
        JSFS_CHECK(session->AllocDeviceBuffer(2ull * 1024 * 1024, &dva).IsOk());
        jsfs_io_seg_t seg{};
        seg.file_offset = kFirst;
        seg.local_dva = dva;
        seg.size = kExtra;
        jsfs_io_batch_t batch{};
        batch.segs = &seg;
        batch.count = 1;
        JSFS_CHECK_EQ(jsfs_submit(file, &batch, nullptr), JSFS_OK);

        JSFS_CHECK_EQ(jsfs_refresh(file, 1), JSFS_ESTALE);
        JSFS_CHECK_EQ(jsfs_refresh(file, 0), JSFS_OK);
        JSFS_CHECK_EQ(jsfs_submit(file, &batch, nullptr), JSFS_OK);

        jsfs::pool::LocalView view;
        JSFS_CHECK(session->backend()->GvaToLocalPtr(jsfs::Gva::From(dva), &view).IsOk());
        JSFS_CHECK(std::memcmp(view.ptr, extra.data(), extra.size()) == 0);
        JSFS_CHECK_EQ(jsfs_close(file, 0), JSFS_OK);
    }

    jsfs_uninit();
    StopDaemon(daemon_pid);
    poold.Stop();
    store.Stop();
    ::rmdir(m0.c_str());

    char pool[128];
    std::snprintf(pool, sizeof(pool), "/dev/shm/jsfs_shm_%016llx",
                  static_cast<unsigned long long>(fsid));
    ::unlink(pool);
    char locator[128];
    std::snprintf(locator, sizeof(locator), "/dev/shm/jsfs_loc_%016llx",
                  static_cast<unsigned long long>(fsid));
    ::unlink(locator);
    char mf[128];
    std::snprintf(mf, sizeof(mf), "/dev/shm/jsfs_pool_%016llx",
                  static_cast<unsigned long long>(fsid));
    ::unlink(mf);
}

JSFS_TEST_MAIN()
