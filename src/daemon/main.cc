#include <fuse_lowlevel.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "daemon_core.h"
#include "fuse_ops.h"

namespace {

bool ParseUint64(const char* text, uint64_t* out)
{
    char* end = nullptr;
    const unsigned long long value = std::strtoull(text, &end, 0);
    if (end == nullptr || *end != '\0') {
        return false;
    }
    *out = value;
    return true;
}

}  // namespace

int main(int argc, char** argv)
{
    jsfs::daemon::DaemonConfig config;
    const char* mountpoint = nullptr;
    for (int i = 1; i + 1 < argc; ++i) {
        uint64_t value = 0;
        if (std::strcmp(argv[i], "--mount") == 0) {
            mountpoint = argv[i + 1];
        } else if (std::strcmp(argv[i], "--fsid") == 0 && ParseUint64(argv[i + 1], &value)) {
            config.fsid = value;
        } else if (std::strcmp(argv[i], "--rank") == 0 && ParseUint64(argv[i + 1], &value)) {
            config.rank_id = static_cast<uint32_t>(value);
        } else if (std::strcmp(argv[i], "--world") == 0 && ParseUint64(argv[i + 1], &value)) {
            config.world_size = static_cast<uint32_t>(value);
        } else if (std::strcmp(argv[i], "--dram") == 0 && ParseUint64(argv[i + 1], &value)) {
            config.max_dram_size = value;
        } else if (std::strcmp(argv[i], "--hbm") == 0 && ParseUint64(argv[i + 1], &value)) {
            config.max_hbm_size = value;
        } else if (std::strcmp(argv[i], "--ttl-ms") == 0 && ParseUint64(argv[i + 1], &value)) {
            config.ttl_ms = value;
        } else if (std::strcmp(argv[i], "--neg-ttl-ms") == 0 &&
                   ParseUint64(argv[i + 1], &value)) {
            config.negative_ttl_ms = value;
        } else if (std::strcmp(argv[i], "--data-dir") == 0) {
            config.data_dir = argv[i + 1];
        } else if (std::strcmp(argv[i], "--backend") == 0) {
            config.backend_name = argv[i + 1];
        }
    }
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--strict") == 0) {
            config.strict = true;
        }
    }
    if (mountpoint == nullptr || config.fsid == 0) {
        std::fprintf(stderr,
                     "usage: jsfs_daemon --mount <dir> --fsid <id> [--rank N] [--world N] "
                     "[--dram bytes] [--ttl-ms N] [--neg-ttl-ms N] [--strict] "
                     "[--data-dir path] [--backend name]\n");
        return 2;
    }

    std::unique_ptr<jsfs::daemon::DaemonCore> core;
    jsfs::Status s = jsfs::daemon::DaemonCore::Create(config, &core);
    if (s.IsError()) {
        std::fprintf(stderr, "jsfs_daemon: init failed: %s\n", s.message().c_str());
        return 1;
    }

    struct fuse_args args = FUSE_ARGS_INIT(0, nullptr);
    fuse_opt_add_arg(&args, "jsfs_daemon");
    if (std::getenv("JSFS_DEBUG") != nullptr) {
        fuse_opt_add_arg(&args, "-d");
    }
    struct fuse_session* session =
        fuse_session_new(&args, jsfs::daemon::GetFuseOps(), sizeof(struct fuse_lowlevel_ops),
                         core.get());
    if (session == nullptr) {
        std::fprintf(stderr, "jsfs_daemon: fuse session create failed\n");
        return 1;
    }
    if (fuse_set_signal_handlers(session) != 0) {
        fuse_session_destroy(session);
        return 1;
    }
    if (fuse_session_mount(session, mountpoint) != 0) {
        std::fprintf(stderr, "jsfs_daemon: mount failed: %s\n", mountpoint);
        fuse_remove_signal_handlers(session);
        fuse_session_destroy(session);
        return 1;
    }
    std::fprintf(stderr, "jsfs_daemon: mounted fsid=%llu root=0x%llx at %s\n",
                 static_cast<unsigned long long>(config.fsid),
                 static_cast<unsigned long long>(core->RootIno()), mountpoint);

    const int loop_result = fuse_session_loop_mt(session, 0);

    fuse_session_unmount(session);
    fuse_remove_signal_handlers(session);
    fuse_session_destroy(session);
    return loop_result < 0 ? 1 : 0;
}
