#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "allocator.h"
#include "extent_tree.h"
#include "gva.h"
#include "meta_access.h"
#include "pool_backend.h"
#include "status.h"

namespace jsfs::daemon {

class DataHost {
public:
    DataHost(meta::MetaStore* store, meta::MetaAllocator* allocator, meta::ExtentTree* extents,
             pool::IPoolBackend* backend);

    Status Init();
    Status Read(Gva file, uint64_t offset, uint64_t size, std::vector<uint8_t>* out);
    Status Write(Gva file, uint64_t offset, const void* data, uint64_t size, uint64_t* written);
    Status Truncate(Gva file, uint64_t new_size, uint64_t now_ms, uint64_t quarantine_ms);

private:
    struct PlanEntry {
        std::vector<meta::ExtentModel> plan;
        uint64_t version_field = 0;
        bool local = false;
    };

    Status LoadPlanCached(Gva file, std::vector<meta::ExtentModel>* out);
    Status ReadRange(Gva from, uint64_t offset, void* out, uint64_t len);
    Status WriteRange(Gva to, uint64_t offset, const void* in, uint64_t len);
    Status ZeroHole(Gva file, uint64_t from, uint64_t to);

    meta::MetaStore* store_;
    meta::MetaAllocator* allocator_;
    meta::ExtentTree* extents_;
    pool::IPoolBackend* backend_;
    std::unique_ptr<uint8_t[]> bounce_;
    std::mutex mutex_;
    std::unordered_map<uint64_t, PlanEntry> plans_;
};

}  // namespace jsfs::daemon
