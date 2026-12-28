#pragma once

#include <cstdint>
#include <vector>

#include "allocator.h"
#include "gva.h"
#include "pool_backend.h"
#include "status.h"

namespace jsfs::meta {

struct MetaBuf {
    alignas(4096) uint8_t data[4096];
};

struct PageBuf {
    alignas(4096) uint8_t data[16384];
};

struct BlockHead {
    uint64_t generation = 0;
    uint64_t sequence = 0;
    uint64_t version_field = 0;
};

class MetaStore {
public:
    MetaStore(pool::IPoolBackend* backend, uint64_t fsid);

    Status Init(MetaAllocator* allocator, uint32_t staging_blocks);

    pool::IPoolBackend* backend() const noexcept;
    uint64_t fsid() const noexcept;

    Status ReadBlock(Gva block, void* out4096) const;
    Status ReadPage(Gva page, void* out16384) const;
    Status ProbeHead(Gva block, BlockHead* out, bool* header_crc_ok) const;
    Status WriteBlock(Gva block, const void* raw4096);
    Status WritePage(Gva page, const void* raw16384);

    Status CreateBlock(uint32_t record_type, Gva parent, uint32_t mode, uint32_t uid, uint32_t gid,
                       Gva* out);

private:
    Status ReadRange(Gva from, void* out, uint64_t size) const;
    Status WriteRange(Gva to, const void* raw, uint64_t size);
    Status NextStaging(Gva* gva, void** ptr) const;

    pool::IPoolBackend* backend_;
    MetaAllocator* allocator_;
    uint64_t fsid_;
    struct Staging {
        Gva gva;
        void* ptr;
    };
    std::vector<Staging> staging_;
    mutable uint32_t next_staging_ = 0;
};

}  // namespace jsfs::meta
