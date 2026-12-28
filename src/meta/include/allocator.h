#pragma once

#include <cstdint>
#include <map>
#include <vector>

#include "gva.h"
#include "pool_backend.h"
#include "status.h"

namespace jsfs::meta {

class MetaAllocator {
public:
    static constexpr uint64_t kPermanent = ~0ull;
    static constexpr uint64_t kSliceSize = 2ull * 1024ull * 1024ull;

    explicit MetaAllocator(pool::IPoolBackend* backend);

    Status Init();
    Status AllocBlock(uint64_t size, Gva* out);
    Status AllocData(uint64_t bytes, pool::GvaInfo* out);
    Status Free(Gva gva, uint64_t size, uint64_t ttl_ms, uint64_t now_ms);
    Status Tick(uint64_t now_ms);

    uint64_t slice_count() const noexcept;
    uint64_t quarantined_count() const noexcept;
    uint64_t free_count() const noexcept;

private:
    Status Grow();

    pool::IPoolBackend* backend_;
    struct Slice {
        Gva gva;
        uint64_t size;
        uint64_t used;
    };
    std::vector<Slice> slices_;
    std::multimap<uint64_t, Gva> freemap_;
    struct Quarantine {
        Gva gva;
        uint64_t size;
        uint64_t expire_ms;
    };
    std::vector<Quarantine> quarantine_;
};

}  // namespace jsfs::meta
