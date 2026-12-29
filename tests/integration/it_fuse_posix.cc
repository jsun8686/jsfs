#include "jsfs_test.h"

#include <fcntl.h>
#include <signal.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

#include "pool_server.h"
#include "store_service.h"

#ifndef JSFS_DAEMON_PATH
#define JSFS_DAEMON_PATH "/nonexistent/jsfs_daemon"
#endif

#ifndef JSFS_MKFS_PATH
#define JSFS_MKFS_PATH "/nonexistent/jsfs_mkfs"
#endif

namespace {

struct DaemonHandle {
    pid_t pid = -1;
    std::string mountpoint;
};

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
                 DaemonHandle* out)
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
    out->pid = pid;
    out->mountpoint = mountpoint;
    return true;
}

void StopDaemon(DaemonHandle* handle)
{
    if (handle->pid <= 0) {
        return;
    }
    kill(handle->pid, SIGTERM);
    int status = 0;
    waitpid(handle->pid, &status, 0);
    handle->pid = -1;
}

bool WaitMountReady(const std::string& mountpoint)
{
    constexpr unsigned long kFuseSuperMagic = 0x65735546ul;
    for (int i = 0; i < 400; ++i) {
        struct statfs vfs = {};
        if (::statfs(mountpoint.c_str(), &vfs) == 0 &&
            static_cast<unsigned long>(vfs.f_type) == kFuseSuperMagic) {
            const std::string probe = mountpoint + "/.__probe";
            int fd = open(probe.c_str(), O_CREAT | O_WRONLY | O_TRUNC, 0644);
            if (fd >= 0) {
                close(fd);
                unlink(probe.c_str());
                return true;
            }
        }
        usleep(50000);
    }
    return false;
}

std::string Path(const std::string& mountpoint, const std::string& name)
{
    return mountpoint + "/" + name;
}

bool WriteFile(const std::string& path, const void* data, size_t size, uint64_t offset)
{
    int fd = open(path.c_str(), O_RDWR | O_CREAT, 0644);
    if (fd < 0) {
        std::fprintf(stderr, "write open failed errno=%d path=%s\n", errno, path.c_str());
        return false;
    }
    const ssize_t n = pwrite(fd, data, size, static_cast<off_t>(offset));
    if (n != static_cast<ssize_t>(size)) {
        std::fprintf(stderr, "pwrite failed errno=%d n=%zd size=%zu path=%s\n", errno, n, size,
                     path.c_str());
    }
    close(fd);
    return n == static_cast<ssize_t>(size);
}

bool ReadFile(const std::string& path, uint64_t offset, size_t size, std::string* out)
{
    int fd = open(path.c_str(), O_RDONLY);
    if (fd < 0) {
        std::fprintf(stderr, "read open failed errno=%d path=%s\n", errno, path.c_str());
        return false;
    }
    std::vector<char> buf(size);
    const ssize_t n = pread(fd, buf.data(), size, static_cast<off_t>(offset));
    if (n < 0) {
        std::fprintf(stderr, "pread failed errno=%d path=%s\n", errno, path.c_str());
    }
    close(fd);
    out->assign(buf.data(), n > 0 ? static_cast<size_t>(n) : 0);
    return true;
}

}  // namespace

JSFS_TEST(posix_mount_full_series)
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
    char base[128];
    std::snprintf(base, sizeof(base), "/tmp/jsfs_it_%d", static_cast<int>(::getpid()));
    const std::string m0 = std::string(base) + "_m0";
    const std::string m1 = std::string(base) + "_m1";
    ::mkdir(m0.c_str(), 0755);
    ::mkdir(m1.c_str(), 0755);

    JSFS_CHECK_EQ(RunCommand(JSFS_MKFS_PATH,
                             {"--fsid", FsidArg(fsid), "--world", "4", "--dram", "536870912",
                              "--hbm", "268435456", "--store", store_addr, "--poold", poold_addr}),
                  0);

    DaemonHandle d0;
    DaemonHandle d1;
    JSFS_CHECK(SpawnDaemon(fsid, store_addr, m0, &d0));
    JSFS_CHECK(WaitMountReady(m0));

    JSFS_CHECK(::mkdir(Path(m0, "a").c_str(), 0755) == 0);
    JSFS_CHECK(::mkdir(Path(m0, "a/b/c").c_str(), 0755) != 0);

    JSFS_CHECK(WriteFile(Path(m0, "a/f.txt"), "hello", 5, 0));
    struct stat st = {};
    JSFS_CHECK(::stat(Path(m0, "a/f.txt").c_str(), &st) == 0);
    JSFS_CHECK_EQ(st.st_size, 5ull);
    JSFS_CHECK(S_ISREG(st.st_mode));

    std::string content;
    JSFS_CHECK(ReadFile(Path(m0, "a/f.txt"), 0, 100, &content));
    JSFS_CHECK_EQ(content, std::string("hello"));

    JSFS_CHECK(WriteFile(Path(m0, "a/f.txt"), " world", 6, 5));
    JSFS_CHECK(::stat(Path(m0, "a/f.txt").c_str(), &st) == 0);
    JSFS_CHECK_EQ(st.st_size, 11ull);
    JSFS_CHECK(ReadFile(Path(m0, "a/f.txt"), 0, 11, &content));
    JSFS_CHECK_EQ(content, std::string("hello world"));

    JSFS_CHECK(::truncate(Path(m0, "a/f.txt").c_str(), 3) == 0);
    JSFS_CHECK(ReadFile(Path(m0, "a/f.txt"), 0, 11, &content));
    JSFS_CHECK_EQ(content, std::string("hel"));

    JSFS_CHECK(::truncate(Path(m0, "a/f.txt").c_str(), 10) == 0);
    JSFS_CHECK(ReadFile(Path(m0, "a/f.txt"), 0, 10, &content));
    JSFS_CHECK_EQ(content, std::string("hel\0\0\0\0\0\0\0", 10));

    {
        const size_t big = 3ull * 1024 * 1024 + 12345;
        std::vector<char> pattern(big);
        for (size_t i = 0; i < big; ++i) {
            pattern[i] = static_cast<char>((i * 31 + 7) & 0xFF);
        }
        JSFS_CHECK(WriteFile(Path(m0, "a/big.bin"), pattern.data(), big, 4096));
        std::string big_read;
        JSFS_CHECK(ReadFile(Path(m0, "a/big.bin"), 4096, big, &big_read));
        JSFS_CHECK_EQ(big_read.size(), big);
        JSFS_CHECK(std::memcmp(big_read.data(), pattern.data(), big) == 0);
        std::string hole_read;
        JSFS_CHECK(ReadFile(Path(m0, "a/big.bin"), 0, 4096, &hole_read));
        JSFS_CHECK(hole_read.size() == 4096);
        bool hole_zero = true;
        for (char c : hole_read) {
            if (c != 0) {
                hole_zero = false;
            }
        }
        JSFS_CHECK(hole_zero);
    }

    JSFS_CHECK(::rename(Path(m0, "a/f.txt").c_str(), Path(m0, "a/g.txt").c_str()) == 0);
    JSFS_CHECK(::stat(Path(m0, "a/f.txt").c_str(), &st) != 0);
    JSFS_CHECK(::stat(Path(m0, "a/g.txt").c_str(), &st) == 0);
    JSFS_CHECK_EQ(st.st_size, 10ull);

    JSFS_CHECK(::symlink("g.txt", Path(m0, "a/lnk").c_str()) == 0);
    char linkbuf[512] = {};
    JSFS_CHECK(::readlink(Path(m0, "a/lnk").c_str(), linkbuf, sizeof(linkbuf) - 1) ==
               static_cast<ssize_t>(5));
    JSFS_CHECK(std::strcmp(linkbuf, "g.txt") == 0);
    JSFS_CHECK(::stat(Path(m0, "a/lnk").c_str(), &st) == 0);
    JSFS_CHECK(::lstat(Path(m0, "a/lnk").c_str(), &st) == 0);
    JSFS_CHECK(S_ISLNK(st.st_mode));

    {
        DIR* dir = opendir(Path(m0, "a").c_str());
        JSFS_CHECK(dir != nullptr);
        int found = 0;
        if (dir != nullptr) {
            struct dirent* de = nullptr;
            while ((de = readdir(dir)) != nullptr) {
                if (std::strcmp(de->d_name, "g.txt") == 0 ||
                    std::strcmp(de->d_name, "big.bin") == 0 ||
                    std::strcmp(de->d_name, "lnk") == 0) {
                    found += 1;
                }
            }
            closedir(dir);
        }
        JSFS_CHECK_EQ(found, 3);
    }

    JSFS_CHECK(::unlink(Path(m0, "a/lnk").c_str()) == 0);
    JSFS_CHECK(::unlink(Path(m0, "a/g.txt").c_str()) == 0);
    JSFS_CHECK(::unlink(Path(m0, "a/big.bin").c_str()) == 0);
    JSFS_CHECK(::rmdir(Path(m0, "a").c_str()) == 0);
    JSFS_CHECK(::stat(Path(m0, "a").c_str(), &st) != 0);

    JSFS_CHECK(SpawnDaemon(fsid, store_addr, m1, &d1));
    JSFS_CHECK(WaitMountReady(m1));

    struct stat miss = {};
    JSFS_CHECK(::stat(Path(m1, "cross.txt").c_str(), &miss) != 0);
    JSFS_CHECK(WriteFile(Path(m1, "cross.txt"), "DATA-1", 6, 0));
    usleep(400000);
    JSFS_CHECK(::stat(Path(m1, "cross.txt").c_str(), &st) == 0);
    JSFS_CHECK_EQ(st.st_size, 6ull);
    JSFS_CHECK(::stat(Path(m0, "cross.txt").c_str(), &st) == 0);
    JSFS_CHECK_EQ(st.st_size, 6ull);
    std::string cross;
    JSFS_CHECK(ReadFile(Path(m0, "cross.txt"), 0, 6, &cross));
    JSFS_CHECK_EQ(cross, std::string("DATA-1"));

    JSFS_CHECK(WriteFile(Path(m0, "cross.txt"), "DATA-2", 6, 6));
    usleep(400000);
    JSFS_CHECK(::stat(Path(m1, "cross.txt").c_str(), &st) == 0);
    JSFS_CHECK_EQ(st.st_size, 12ull);
    JSFS_CHECK(ReadFile(Path(m1, "cross.txt"), 0, 12, &cross));
    JSFS_CHECK_EQ(cross, std::string("DATA-1DATA-2"));

    JSFS_CHECK(::unlink(Path(m0, "cross.txt").c_str()) == 0);
    usleep(400000);
    JSFS_CHECK(::stat(Path(m1, "cross.txt").c_str(), &st) != 0);

    StopDaemon(&d1);
    StopDaemon(&d0);
    poold.Stop();
    store.Stop();
    ::rmdir(m1.c_str());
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
