#include <fcntl.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "dir_tree.h"
#include "gva.h"
#include "layout.h"
#include "meta_access.h"
#include "pool_backend.h"
#include "session.h"
#include "status.h"

namespace {

using jsfs::Code;
using jsfs::Gva;
using jsfs::Status;
using jsfs::client::Session;
using jsfs::client::SessionConfig;
using jsfs::meta::DirEntryModel;
using jsfs::meta::MetaBuf;

constexpr unsigned long kFuseSuperMagic = 0x65735546ul;
constexpr uint32_t kMetaEntries = 1000;

double NowSec()
{
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::duration<double>>(now).count();
}

std::vector<double> Percentiles(std::vector<double> samples, const std::vector<double>& ps)
{
    std::sort(samples.begin(), samples.end());
    std::vector<double> out;
    for (const double p : ps) {
        if (samples.empty()) {
            out.push_back(0.0);
            continue;
        }
        const size_t idx = std::min(samples.size() - 1,
                                    static_cast<size_t>(p * static_cast<double>(samples.size())));
        out.push_back(samples[idx]);
    }
    return out;
}

void PrintLine(const std::string& line, FILE* csv)
{
    std::printf("%s\n", line.c_str());
    if (csv != nullptr) {
        std::fprintf(csv, "%s\n", line.c_str());
    }
}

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

bool ParseStorelessEnv(SessionConfig* config)
{
    const char* dir = std::getenv("JSFS_DATA_DIR");
    if (dir != nullptr && dir[0] != '\0') {
        config->data_dir = dir;
    }
    const char* rank = std::getenv("JSFS_RANK");
    if (rank != nullptr && rank[0] != '\0') {
        config->rank_id = static_cast<uint32_t>(std::strtoul(rank, nullptr, 0));
    }
    return true;
}

class CopyBench {
public:
    explicit CopyBench(Session* session) : session_(session) {}

    Status Run(uint32_t segments, uint64_t seg_bytes, uint32_t rounds, FILE* csv)
    {
        jsfs::pool::IPoolBackend* backend = session_->backend();
        const uint64_t total = static_cast<uint64_t>(segments) * seg_bytes;
        jsfs::pool::GvaInfo src;
        jsfs::pool::GvaInfo dst;
        Status s = backend->Allocate(total, jsfs::pool::Media::HOST, &src);
        if (s.IsError()) {
            return s;
        }
        s = backend->Allocate(total, jsfs::pool::Media::HOST, &dst);
        if (s.IsError()) {
            return s;
        }
        jsfs::pool::LocalView src_view;
        jsfs::pool::LocalView dst_view;
        s = backend->GvaToLocalPtr(src.gva, &src_view);
        if (s.IsError()) {
            return s;
        }
        s = backend->GvaToLocalPtr(dst.gva, &dst_view);
        if (s.IsError()) {
            return s;
        }
        std::memset(src_view.ptr, 0x5A, total);

        std::vector<uint64_t> sources(segments, 0);
        std::vector<uint64_t> destinations(segments, 0);
        std::vector<uint64_t> sizes(segments, seg_bytes);
        for (uint32_t i = 0; i < segments; ++i) {
            sources[i] = src.gva.Value() + static_cast<uint64_t>(i) * seg_bytes;
            destinations[i] = dst.gva.Value() + static_cast<uint64_t>(i) * seg_bytes;
        }
        jsfs::pool::DeviceBatchDesc desc;
        desc.sources = sources.data();
        desc.destinations = destinations.data();
        desc.data_sizes = sizes.data();
        desc.batch_size = segments;

        s = backend->DeviceBatchCopy(desc, nullptr);
        if (s.IsError()) {
            return s;
        }
        s = backend->Wait();
        if (s.IsError()) {
            return s;
        }

        const double begin = NowSec();
        for (uint32_t r = 0; r < rounds; ++r) {
            s = backend->DeviceBatchCopy(desc, nullptr);
            if (s.IsError()) {
                return s;
            }
            s = backend->Wait();
            if (s.IsError()) {
                return s;
            }
        }
        const double elapsed = NowSec() - begin;
        const double gbps = static_cast<double>(total) * rounds / (elapsed * 1e9);
        const double us_per_batch = elapsed * 1e6 / rounds;
        char line[256];
        std::snprintf(line, sizeof(line),
                      "suite=copy,segs=%u,seg_bytes=%llu,rounds=%u,gbps=%.3f,us_per_batch=%.1f",
                      segments, static_cast<unsigned long long>(seg_bytes), rounds, gbps,
                      us_per_batch);
        PrintLine(line, csv);
        return Status::Ok();
    }

private:
    Session* session_ = nullptr;
};

class MetaBench {
public:
    explicit MetaBench(Session* session) : session_(session) {}

    Status Build(std::string* err)
    {
        root_ = session_->root_gva();
        for (uint32_t i = 0; i < kMetaEntries; ++i) {
            Gva child;
            Status s = session_->store()->CreateBlock(jsfs::meta::kRecordFile, root_, 0644, 0, 0,
                                                      &child);
            if (s.IsError()) {
                *err = "create block failed: " + s.message();
                return s;
            }
            DirEntryModel entry;
            entry.name = "f" + std::to_string(i);
            entry.child_gva = child;
            entry.child_gen = 1;
            entry.type = static_cast<uint8_t>(jsfs::meta::kRecordFile);
            s = session_->dir_tree()->Insert(root_, entry);
            if (s.IsError()) {
                *err = "insert entry failed: " + s.message();
                return s;
            }
            children_.push_back(child);
        }
        return Status::Ok();
    }

    void RunLookup(uint32_t rounds, FILE* csv)
    {
        std::vector<double> samples;
        samples.reserve(rounds);
        uint32_t seed = 12345;
        DirEntryModel entry;
        for (uint32_t r = 0; r < rounds; ++r) {
            seed = seed * 1103515245 + 12345;
            const uint32_t idx = (seed >> 8) % kMetaEntries;
            const double begin = NowSec();
            (void)session_->dir_tree()->Lookup(root_, "f" + std::to_string(idx), &entry);
            samples.push_back((NowSec() - begin) * 1e6);
        }
        const std::vector<double> p = Percentiles(samples, {0.5, 0.99});
        char line[256];
        std::snprintf(line, sizeof(line),
                      "suite=meta,op=lookup,n=%u,p50_us=%.3f,p99_us=%.3f", rounds, p[0], p[1]);
        PrintLine(line, csv);
    }

    void RunReadBlock(uint32_t rounds, FILE* csv)
    {
        std::vector<double> samples;
        samples.reserve(rounds);
        uint32_t seed = 67890;
        MetaBuf buf;
        for (uint32_t r = 0; r < rounds; ++r) {
            seed = seed * 1103515245 + 12345;
            const uint32_t idx = (seed >> 8) % kMetaEntries;
            const double begin = NowSec();
            (void)session_->store()->ReadBlock(children_[idx], buf.data);
            samples.push_back((NowSec() - begin) * 1e6);
        }
        const std::vector<double> p = Percentiles(samples, {0.5, 0.99});
        char line[256];
        std::snprintf(line, sizeof(line),
                      "suite=meta,op=read_block,n=%u,p50_us=%.3f,p99_us=%.3f", rounds, p[0], p[1]);
        PrintLine(line, csv);
    }

private:
    Session* session_ = nullptr;
    Gva root_;
    std::vector<Gva> children_;
};

int FuseBench(const std::string& mount, uint32_t rounds, FILE* csv)
{
    struct statfs vfs = {};
    if (::statfs(mount.c_str(), &vfs) != 0 ||
        static_cast<unsigned long>(vfs.f_type) != kFuseSuperMagic) {
        std::fprintf(stderr, "jsfs_bench: not a fuse mount: %s\n", mount.c_str());
        return 1;
    }
    const std::string path = mount + "/bench.bin";
    const uint64_t total = 64ull * 1024 * 1024;
    std::vector<uint8_t> buffer(2ull * 1024 * 1024, 0xC3);

    int fd = ::open(path.c_str(), O_RDWR | O_CREAT, 0644);
    if (fd < 0) {
        std::fprintf(stderr, "jsfs_bench: open failed: %s\n", path.c_str());
        return 1;
    }
    uint64_t written = 0;
    const double wbegin = NowSec();
    while (written < total) {
        const uint64_t chunk = std::min<uint64_t>(buffer.size(), total - written);
        const ssize_t n = ::pwrite(fd, buffer.data(), chunk, static_cast<off_t>(written));
        if (n != static_cast<ssize_t>(chunk)) {
            ::close(fd);
            std::fprintf(stderr, "jsfs_bench: short write\n");
            return 1;
        }
        written += chunk;
    }
    const double welapsed = NowSec() - wbegin;
    char wline[256];
    std::snprintf(wline, sizeof(wline), "suite=fuse,op=seq_write,bytes=%llu,mbps=%.1f",
                  static_cast<unsigned long long>(total), total / welapsed / 1e6);
    PrintLine(wline, csv);

    uint64_t read_bytes = 0;
    const double rbegin = NowSec();
    while (read_bytes < total) {
        const uint64_t chunk = std::min<uint64_t>(buffer.size(), total - read_bytes);
        const ssize_t n = ::pread(fd, buffer.data(), chunk, static_cast<off_t>(read_bytes));
        if (n != static_cast<ssize_t>(chunk)) {
            ::close(fd);
            std::fprintf(stderr, "jsfs_bench: short read\n");
            return 1;
        }
        read_bytes += chunk;
    }
    const double relapsed = NowSec() - rbegin;
    char rline[256];
    std::snprintf(rline, sizeof(rline), "suite=fuse,op=seq_read,bytes=%llu,mbps=%.1f",
                  static_cast<unsigned long long>(total), total / relapsed / 1e6);
    PrintLine(rline, csv);

    std::vector<double> samples;
    samples.reserve(rounds);
    for (uint32_t r = 0; r < rounds; ++r) {
        const double begin = NowSec();
        (void)::pread(fd, buffer.data(), 4096, (r * 4096) % static_cast<off_t>(total));
        samples.push_back((NowSec() - begin) * 1e6);
    }
    ::close(fd);
    ::unlink(path.c_str());
    const std::vector<double> p = Percentiles(samples, {0.5, 0.99});
    char pline[256];
    std::snprintf(pline, sizeof(pline), "suite=fuse,op=rand_4k,n=%u,p50_us=%.3f,p99_us=%.3f",
                  rounds, p[0], p[1]);
    PrintLine(pline, csv);
    return 0;
}

}  // namespace

int main(int argc, char** argv)
{
    uint64_t fsid = 0;
    std::string suite = "all";
    std::string mount;
    std::string csv_path;
    uint64_t rounds = 50;
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::strcmp(argv[i], "--fsid") == 0 && ParseUint64(argv[i + 1], &fsid)) {
        } else if (std::strcmp(argv[i], "--suite") == 0) {
            suite = argv[i + 1];
        } else if (std::strcmp(argv[i], "--mount") == 0) {
            mount = argv[i + 1];
        } else if (std::strcmp(argv[i], "--csv") == 0) {
            csv_path = argv[i + 1];
        } else if (std::strcmp(argv[i], "--rounds") == 0 &&
                   ParseUint64(argv[i + 1], &rounds)) {
        }
    }
    if (fsid == 0) {
        std::fprintf(stderr,
                     "usage: jsfs_bench --fsid <id> [--suite all|copy|meta|fuse] "
                     "[--mount <dir>] [--rounds N] [--csv <file>]\n");
        return 2;
    }

    FILE* csv = nullptr;
    if (!csv_path.empty()) {
        csv = std::fopen(csv_path.c_str(), "w");
        if (csv == nullptr) {
            std::fprintf(stderr, "jsfs_bench: csv open failed: %s\n", csv_path.c_str());
            return 1;
        }
    }

    const bool want_copy = suite == "all" || suite.find("copy") != std::string::npos;
    const bool want_meta = suite == "all" || suite.find("meta") != std::string::npos;
    const bool want_fuse = suite == "all" || suite.find("fuse") != std::string::npos;

    if (want_copy || want_meta) {
        SessionConfig config;
        config.fsid = fsid;
        ParseStorelessEnv(&config);
        std::unique_ptr<Session> session;
        Status s = Session::Create(config, &session);
        if (s.IsError()) {
            std::fprintf(stderr, "jsfs_bench: session create failed: %s\n", s.message().c_str());
            if (csv != nullptr) {
                std::fclose(csv);
            }
            return 1;
        }

        if (want_copy) {
            CopyBench copy(session.get());
            const struct {
                uint32_t segments;
                uint64_t seg_bytes;
            } cases[] = {{4096, 4096}, {512, 64 * 1024}, {64, 2ull * 1024 * 1024}};
            for (const auto& item : cases) {
                s = copy.Run(item.segments, item.seg_bytes, static_cast<uint32_t>(rounds), csv);
                if (s.IsError()) {
                    std::fprintf(stderr, "jsfs_bench: copy case failed: %s\n",
                                 s.message().c_str());
                    if (csv != nullptr) {
                        std::fclose(csv);
                    }
                    return 1;
                }
            }
        }

        if (want_meta) {
            MetaBench meta(session.get());
            std::string err;
            s = meta.Build(&err);
            if (s.IsError()) {
                std::fprintf(stderr, "jsfs_bench: meta build failed: %s\n", err.c_str());
                if (csv != nullptr) {
                    std::fclose(csv);
                }
                return 1;
            }
            meta.RunLookup(static_cast<uint32_t>(rounds) * 10, csv);
            meta.RunReadBlock(static_cast<uint32_t>(rounds) * 10, csv);
        }
    }

    if (want_fuse) {
        if (mount.empty()) {
            std::fprintf(stderr, "jsfs_bench: fuse suite requires --mount\n");
            if (csv != nullptr) {
                std::fclose(csv);
            }
            return 2;
        }
        const int rc = FuseBench(mount, static_cast<uint32_t>(rounds), csv);
        if (rc != 0) {
            if (csv != nullptr) {
                std::fclose(csv);
            }
            return rc;
        }
    }

    if (csv != nullptr) {
        std::fclose(csv);
    }
    return 0;
}
