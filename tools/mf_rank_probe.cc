#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "mf_pool_backend.h"
#include "pool_registry.h"
#include "poold_client.h"
#include "status.h"

namespace {

constexpr uint64_t k2M = 2ull * 1024 * 1024;
constexpr uint64_t kDram = 64ull * 1024 * 1024;
constexpr uint64_t kHbm = 32ull * 1024 * 1024;
constexpr uint64_t kHostGvaBase = 0x280000000000ull;
constexpr uint32_t kSegs = 8;
constexpr uint64_t kSegSize = 256ull * 1024;
constexpr uint32_t kTotalBytes = kSegs * kSegSize;
constexpr uint32_t kVerifyTimeoutMs = 30000;

bool ParseAddr(const std::string& addr, std::string* host, uint16_t* port)
{
    const size_t colon = addr.find(':');
    if (colon == std::string::npos || colon == 0) {
        return false;
    }
    *host = addr.substr(0, colon);
    *port = static_cast<uint16_t>(std::strtoul(addr.c_str() + colon + 1, nullptr, 10));
    return *port != 0;
}

uint8_t PatternByte(uint64_t index, uint32_t seed_rank)
{
    return static_cast<uint8_t>((index * 17 + seed_rank) & 0xFF);
}

}  // namespace

int main(int argc, char** argv)
{
    uint64_t fsid = 0;
    uint32_t rank = 0;
    uint32_t peer_rank = 1;
    std::string poold_addr;
    std::string phase;

    for (int i = 1; i + 1 < argc; i += 2) {
        const std::string key = argv[i];
        const std::string value = argv[i + 1];
        if (key == "--fsid") {
            fsid = std::strtoull(value.c_str(), nullptr, 0);
        } else if (key == "--rank") {
            rank = static_cast<uint32_t>(std::strtoul(value.c_str(), nullptr, 0));
        } else if (key == "--peer-rank") {
            peer_rank = static_cast<uint32_t>(std::strtoul(value.c_str(), nullptr, 0));
        } else if (key == "--poold") {
            poold_addr = value;
        } else if (key == "--phase") {
            phase = value;
        }
    }

    if (fsid == 0 || poold_addr.empty() ||
        (phase != "create" && phase != "submit" && phase != "verify")) {
        std::fprintf(stderr,
                     "usage: mf_rank_probe --fsid <id> --rank N --peer-rank N "
                     "--poold host:port --phase create|submit|verify\n");
        return 2;
    }

    std::string poold_host;
    uint16_t poold_port = 0;
    if (!ParseAddr(poold_addr, &poold_host, &poold_port)) {
        std::fprintf(stderr, "mf_rank_probe: invalid poold address: %s\n", poold_addr.c_str());
        return 2;
    }

    jsfs::pool::PooldClient poold;
    jsfs::Status s = poold.Connect(poold_host, poold_port);
    if (s.IsError()) {
        std::fprintf(stderr, "mf_rank_probe: poold connect failed: %s\n", s.message().c_str());
        return 1;
    }
    if (phase == "create") {
        s = poold.Create(fsid, 2, kDram, kHbm);
        if (s.IsError() && s.code() != jsfs::Code::Eexists) {
            std::fprintf(stderr, "mf_rank_probe: pool create failed: %s\n", s.message().c_str());
            return 1;
        }
        std::printf("mf_rank_probe: pool created fsid=%llu world=2\n",
                    static_cast<unsigned long long>(fsid));
        return 0;
    }
    s = poold.Join(fsid, rank, 60000);
    if (s.IsError()) {
        std::fprintf(stderr, "mf_rank_probe: poold join failed: %s\n", s.message().c_str());
        return 1;
    }

    auto backend = jsfs::pool::CreatePoolBackend("mf");
    if (backend == nullptr) {
        std::fprintf(stderr, "mf_rank_probe: mf backend unavailable\n");
        return 1;
    }
    jsfs::pool::PoolConfig config;
    config.fsid = fsid;
    config.world_size = poold.world();
    config.rank_id = poold.rank();
    config.max_dram_size = poold.max_dram();
    config.max_hbm_size = poold.max_hbm();
    config.poold = &poold;
    s = backend->Join(config);
    if (s.IsError()) {
        std::fprintf(stderr, "mf_rank_probe: pool join failed: %s\n", s.message().c_str());
        return 1;
    }

    const uint64_t src_base = kHostGvaBase + static_cast<uint64_t>(poold.rank()) * poold.max_dram();
    const uint64_t dst_base =
        kHostGvaBase + static_cast<uint64_t>(peer_rank) * poold.max_dram();
    const uint32_t src_rank = poold.rank();

    if (phase == "submit") {
        std::vector<uint8_t> pattern(static_cast<size_t>(kTotalBytes));
        for (uint64_t i = 0; i < kTotalBytes; ++i) {
            pattern[static_cast<size_t>(i)] = PatternByte(i, src_rank);
        }
        s = backend->WriteRange(jsfs::Gva::From(src_base), pattern.data(), kTotalBytes);
        if (s.IsError()) {
            std::fprintf(stderr, "mf_rank_probe: write source failed: %s\n", s.message().c_str());
            return 1;
        }

        std::vector<uint64_t> src(kSegs);
        std::vector<uint64_t> dst(kSegs);
        std::vector<uint64_t> sizes(kSegs, kSegSize);
        for (uint32_t i = 0; i < kSegs; ++i) {
            src[i] = src_base + i * kSegSize;
            dst[i] = dst_base + i * kSegSize;
        }
        jsfs::pool::DeviceBatchDesc batch;
        batch.sources = src.data();
        batch.destinations = dst.data();
        batch.data_sizes = sizes.data();
        batch.batch_size = kSegs;
        s = backend->DeviceBatchCopy(batch, nullptr);
        if (s.IsError()) {
            std::fprintf(stderr, "mf_rank_probe: batch copy failed: %s\n", s.message().c_str());
            backend->Shutdown();
            return 1;
        }
        backend->Wait();
        std::printf("mf_rank_probe: rank=%u submitted %u bytes to rank=%u\n", src_rank,
                    kTotalBytes, peer_rank);
    } else {
        std::vector<uint8_t> expected(static_cast<size_t>(kTotalBytes));
        for (uint64_t i = 0; i < kTotalBytes; ++i) {
            expected[static_cast<size_t>(i)] = PatternByte(i, peer_rank);
        }
        std::vector<uint8_t> bytes(static_cast<size_t>(kTotalBytes));
        bool matched = false;
        for (uint32_t waited = 0; waited < kVerifyTimeoutMs / 50; ++waited) {
            matched = true;
            s = backend->ReadRange(jsfs::Gva::From(src_base), bytes.data(), kTotalBytes);
            if (s.IsError()) {
                matched = false;
            } else {
                for (uint64_t i = 0; i < kTotalBytes; ++i) {
                    if (bytes[static_cast<size_t>(i)] != expected[static_cast<size_t>(i)]) {
                        matched = false;
                        break;
                    }
                }
            }
            if (matched) {
                break;
            }
            usleep(50000);
        }
        if (!matched) {
            std::fprintf(stderr, "mf_rank_probe: rank=%u data mismatch after %ums\n", src_rank,
                         kVerifyTimeoutMs);
            backend->Shutdown();
            return 1;
        }
        std::printf("mf_rank_probe: rank=%u verified %u bytes from rank=%u\n", src_rank,
                    kTotalBytes, peer_rank);
    }

    backend->Shutdown();
    return 0;
}
