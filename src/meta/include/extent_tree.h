#pragma once

#include <cstdint>
#include <utility>
#include <vector>

#include "allocator.h"
#include "gva.h"
#include "layout.h"
#include "meta_access.h"
#include "status.h"

namespace jsfs::meta {

class ExtentTree {
public:
    ExtentTree(MetaStore* store, MetaAllocator* allocator);

    Status LoadPlan(Gva file, std::vector<ExtentModel>* out);
    Status AddExtent(Gva file, const ExtentModel& extent);
    Status CommitValid(Gva file, uint64_t size, uint64_t mtime);
    Status Truncate(Gva file, uint64_t new_size, uint64_t mtime,
                    std::vector<std::pair<Gva, uint64_t>>* freed_extents);

private:
    Status ReadFileBlock(Gva file, MetaBuf* buf);
    Status AppendExtentPage(Gva file, MetaBuf* buf, Gva* new_page);
    Status BumpVersion(Gva file, MetaBuf* buf);

    MetaStore* store_;
    MetaAllocator* allocator_;
};

}  // namespace jsfs::meta
