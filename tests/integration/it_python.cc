#include "jsfs_test.h"

#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "pool_server.h"
#include "store_service.h"

#ifndef JSFS_MKFS_PATH
#define JSFS_MKFS_PATH "/nonexistent/jsfs_mkfs"
#endif

#ifndef JSFS_DAEMON_PATH
#define JSFS_DAEMON_PATH "/nonexistent/jsfs_daemon"
#endif

#ifndef JSFS_PYTHON_EXAMPLE
#define JSFS_PYTHON_EXAMPLE "/nonexistent/py_training.py"
#endif

#ifndef JSFS_PYTHON_DIR
#define JSFS_PYTHON_DIR "/nonexistent"
#endif

#ifndef JSFS_PYTHON_BIN
#define JSFS_PYTHON_BIN "python3"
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

}  // namespace

JSFS_TEST(python_example_end_to_end)
{
    if (access("/dev/fuse", R_OK | W_OK) != 0) {
        std::printf("SKIP no /dev/fuse available\n");
        std::exit(77);
    }
    if (access(JSFS_MKFS_PATH, X_OK) != 0 || access(JSFS_DAEMON_PATH, X_OK) != 0) {
        std::printf("SKIP daemon tools unavailable\n");
        std::exit(77);
    }
    if (access(JSFS_PYTHON_EXAMPLE, R_OK) != 0) {
        std::printf("SKIP python example unavailable\n");
        std::exit(77);
    }
    if (::system(JSFS_PYTHON_BIN " -c 'import pybind11'") != 0) {
        std::printf("SKIP pybind11 unavailable\n");
        std::exit(77);
    }

    jsfs::control::StoreService store;
    JSFS_CHECK(store.Start("127.0.0.1", 0).IsOk());
    char store_addr[32];
    std::snprintf(store_addr, sizeof(store_addr), "127.0.0.1:%u",
                  static_cast<unsigned>(store.port()));
    jsfs::pool::PoolServer poold;
    JSFS_CHECK(poold.Start("127.0.0.1", 0).IsOk());
    char poold_addr[32];
    std::snprintf(poold_addr, sizeof(poold_addr), "127.0.0.1:%u",
                  static_cast<unsigned>(poold.port()));

    const uint64_t fsid = (static_cast<uint64_t>(::getpid()) << 32) ^
                          static_cast<uint64_t>(::time(nullptr));
    char base[128];
    std::snprintf(base, sizeof(base), "/tmp/jsfs_itpy_%d", static_cast<int>(::getpid()));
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

    const std::string train_path = m0 + "/train.bin";
    const int fd = open(train_path.c_str(), O_CREAT | O_WRONLY, 0644);
    JSFS_CHECK(fd >= 0);
    if (fd >= 0) {
        close(fd);
    }

    char fsid_env[32];
    std::snprintf(fsid_env, sizeof(fsid_env), "0x%llx",
                  static_cast<unsigned long long>(fsid));
    ::setenv("JSFS_IT_FSID", fsid_env, 1);
    ::setenv("JSFS_IT_STORE", store_addr, 1);

    std::string command = std::string("PYTHONPATH=") + JSFS_PYTHON_DIR + " " +
                           JSFS_PYTHON_BIN + " " + JSFS_PYTHON_EXAMPLE;
    JSFS_CHECK_EQ(std::system(command.c_str()), 0);

    ::unsetenv("JSFS_IT_FSID");
    ::unsetenv("JSFS_IT_STORE");

    StopDaemon(daemon_pid);
    poold.Stop();
    store.Stop();
    ::unlink(train_path.c_str());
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
