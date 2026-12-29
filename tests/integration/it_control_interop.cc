#include "jsfs_test.h"

#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "cabi_internal.h"
#include "jsfs.h"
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
        argv.push_back(const_cast<char*>("5000"));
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

std::string StoreAddr(uint16_t port)
{
    char buf[32];
    std::snprintf(buf, sizeof(buf), "127.0.0.1:%u", static_cast<unsigned>(port));
    return buf;
}

void UnlinkPoolFiles(uint64_t fsid)
{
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

bool WaitFileContent(const std::string& path, const std::vector<uint8_t>& expect,
                     uint64_t deadline_ms)
{
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(deadline_ms);
    std::string content;
    while (std::chrono::steady_clock::now() < deadline) {
        if (!ReadFileAt(path, 0, expect.size(), &content)) {
            return false;
        }
        if (content.size() == expect.size() &&
            std::memcmp(content.data(), expect.data(), expect.size()) == 0) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return false;
}

}  // namespace

JSFS_TEST(control_interop_bootstrap_and_inval)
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
    const std::string store_addr = StoreAddr(store.port());
    jsfs::pool::PoolServer poold;
    JSFS_CHECK(poold.Start("127.0.0.1", 0).IsOk());
    const std::string poold_addr = StoreAddr(poold.port());

    const uint64_t fsid = (static_cast<uint64_t>(::getpid()) << 32) ^
                          static_cast<uint64_t>(::time(nullptr));
    char base[128];
    std::snprintf(base, sizeof(base), "/tmp/jsfs_it3_%d", static_cast<int>(::getpid()));
    const std::string m0 = std::string(base) + "_m0";
    ::mkdir(m0.c_str(), 0755);

    JSFS_CHECK_EQ(RunCommand(JSFS_MKFS_PATH,
                             {"--fsid", FsidArg(fsid), "--world", "4", "--dram", "536870912",
                              "--hbm", "268435456", "--store", store_addr,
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
    JSFS_CHECK(session->control_store() != nullptr);
    JSFS_CHECK_EQ(session->data_dir(), std::string("/dev/shm"));

    {
        const uint64_t kLen = 2ull * 1024 * 1024 + 4096;
        const std::vector<uint8_t> first = Pattern(kLen, 3);
        JSFS_CHECK(WriteFileAt(Path(m0, "inval.bin"), 0, first.data(), first.size()));

        std::string cached;
        JSFS_CHECK(ReadFileAt(Path(m0, "inval.bin"), 0, kLen, &cached));
        JSFS_CHECK(std::memcmp(cached.data(), first.data(), first.size()) == 0);

        jsfs_file_t* file = nullptr;
        JSFS_CHECK_EQ(jsfs_open("/inval.bin", JSFS_OPEN_READ | JSFS_OPEN_WRITE, nullptr, &file),
                      JSFS_OK);

        const std::vector<uint8_t> second = Pattern(kLen, 77);
        uint64_t dva = 0;
        JSFS_CHECK(session->AllocDeviceBuffer(kLen, &dva).IsOk());
        jsfs::pool::LocalView view;
        JSFS_CHECK(session->backend()->GvaToLocalPtr(jsfs::Gva::From(dva), &view).IsOk());
        std::memcpy(view.ptr, second.data(), second.size());

        JSFS_CHECK_EQ(jsfs_prepare_write(file, 0, kLen), JSFS_OK);
        jsfs_io_seg_t seg{};
        seg.file_offset = 0;
        seg.local_dva = dva;
        seg.size = kLen;
        seg.is_write = 1;
        jsfs_io_batch_t batch{};
        batch.segs = &seg;
        batch.count = 1;
        JSFS_CHECK_EQ(jsfs_submit(file, &batch, nullptr), JSFS_OK);
        JSFS_CHECK_EQ(jsfs_commit(file, 0), JSFS_OK);

        JSFS_CHECK(WaitFileContent(Path(m0, "inval.bin"), second, 5000));
        JSFS_CHECK_EQ(jsfs_close(file, 0), JSFS_OK);
    }

    jsfs_uninit();
    StopDaemon(daemon_pid);
    poold.Stop();
    store.Stop();
    ::rmdir(m0.c_str());
    UnlinkPoolFiles(fsid);
}

JSFS_TEST(control_interop_store_required)
{
    jsfs::control::StoreService store;
    JSFS_CHECK(store.Start("127.0.0.1", 0).IsOk());

    jsfs_config_t cfg;
    std::memset(&cfg, 0, sizeof(cfg));
    cfg.struct_size = sizeof(jsfs_config_t);
    cfg.abi_version = JSFS_ABI_VERSION;
    cfg.fsid = 0x1234567812345678ull;
    std::snprintf(cfg.store_url, sizeof(cfg.store_url), "%s", StoreAddr(store.port()).c_str());
    JSFS_CHECK_EQ(jsfs_init(&cfg), JSFS_ENOENT);

    store.Stop();
}

namespace {

std::vector<std::string> ListDir(const std::string& path)
{
    std::vector<std::string> names;
    DIR* dir = ::opendir(path.c_str());
    if (dir == nullptr) {
        return names;
    }
    struct dirent* item = nullptr;
    while ((item = ::readdir(dir)) != nullptr) {
        const std::string name = item->d_name;
        if (name != "." && name != "..") {
            names.push_back(name);
        }
    }
    ::closedir(dir);
    return names;
}

bool WaitDirHas(const std::string& path, const std::vector<std::string>& expect, uint64_t deadline_ms)
{
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(deadline_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        const std::vector<std::string> names = ListDir(path);
        bool all = true;
        for (const std::string& want : expect) {
            if (std::find(names.begin(), names.end(), want) == names.end()) {
                all = false;
                break;
            }
        }
        if (all) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return false;
}

}  // namespace

JSFS_TEST(control_interop_dual_daemon_meta_mutex)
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
    const std::string store_addr = StoreAddr(store.port());
    jsfs::pool::PoolServer poold;
    JSFS_CHECK(poold.Start("127.0.0.1", 0).IsOk());
    const std::string poold_addr = StoreAddr(poold.port());

    const uint64_t fsid = (static_cast<uint64_t>(::getpid()) << 32) ^
                          static_cast<uint64_t>(::time(nullptr)) ^ 0x5A5A5A5Aull;
    char base[128];
    std::snprintf(base, sizeof(base), "/tmp/jsfs_it4_%d", static_cast<int>(::getpid()));
    const std::string m0 = std::string(base) + "_m0";
    const std::string m1 = std::string(base) + "_m1";
    ::mkdir(m0.c_str(), 0755);
    ::mkdir(m1.c_str(), 0755);

    JSFS_CHECK_EQ(RunCommand(JSFS_MKFS_PATH,
                             {"--fsid", FsidArg(fsid), "--world", "4", "--dram", "536870912",
                              "--hbm", "268435456", "--store", store_addr,
                              "--poold", poold_addr}),
                  0);

    pid_t daemon0 = -1;
    pid_t daemon1 = -1;
    JSFS_CHECK(SpawnDaemon(fsid, store_addr, m0, &daemon0));
    JSFS_CHECK(SpawnDaemon(fsid, store_addr, m1, &daemon1));
    JSFS_CHECK(WaitMountReady(m0));
    JSFS_CHECK(WaitMountReady(m1));

    constexpr int kNames = 20;
    std::atomic<int> ready(0);
    std::atomic<int> go(0);
    std::vector<int> rc0(kNames, -1);
    std::vector<int> err0(kNames, 0);
    std::vector<int> rc1(kNames, -1);
    std::vector<int> err1(kNames, 0);

    auto worker = [&ready, &go](const std::string& mountpoint, std::vector<int>* rc,
                                std::vector<int>* err) {
        ready.fetch_add(1);
        while (go.load() == 0) {
            std::this_thread::yield();
        }
        for (int i = 0; i < kNames; ++i) {
            const std::string path = mountpoint + "/d" + std::to_string(i);
            for (int attempt = 0; attempt < 50; ++attempt) {
                (*rc)[i] = ::mkdir(path.c_str(), 0755);
                (*err)[i] = errno;
                if ((*rc)[i] == 0 || (*err)[i] != EAGAIN) {
                    break;
                }
                usleep(5000);
            }
        }
    };

    std::thread side0(worker, m0, &rc0, &err0);
    std::thread side1(worker, m1, &rc1, &err1);
    while (ready.load() < 2) {
        usleep(1000);
    }
    go.store(1);
    side0.join();
    side1.join();

    for (int i = 0; i < kNames; ++i) {
        const bool ok0 = rc0[i] == 0;
        const bool ok1 = rc1[i] == 0;
        JSFS_CHECK(ok0 != ok1);
        if (ok0) {
            JSFS_CHECK_EQ(err1[i], EEXIST);
        } else {
            JSFS_CHECK_EQ(err0[i], EEXIST);
        }
    }

    std::vector<std::string> expect;
    for (int i = 0; i < kNames; ++i) {
        expect.push_back("d" + std::to_string(i));
    }
    JSFS_CHECK(WaitDirHas(m0, expect, 8000));
    JSFS_CHECK(WaitDirHas(m1, expect, 8000));

    StopDaemon(daemon1);
    StopDaemon(daemon0);
    poold.Stop();
    store.Stop();

    for (int i = 0; i < kNames; ++i) {
        const std::string path = m0 + "/d" + std::to_string(i);
        ::rmdir(path.c_str());
    }
    ::rmdir(m1.c_str());
    ::rmdir(m0.c_str());
    UnlinkPoolFiles(fsid);
}

JSFS_TEST_MAIN()
