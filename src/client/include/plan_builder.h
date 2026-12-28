#pragma once

#include <cstdint>
#include <vector>

#include "extent_tree.h"
#include "gva.h"
#include "meta_access.h"
#include "status.h"

namespace jsfs::client {

struct PlanSeg {
    uint64_t file_off = 0;
    Gva pool_gva;
    uint64_t len = 0;
    bool is_zero = false;
};

struct ReadPlan {
    std::vector<PlanSeg> segs;
    uint64_t file_size = 0;
    uint64_t layout_epoch = 0;
};

Status CompileReadPlan(meta::MetaStore* store, meta::ExtentTree* extents, Gva file, ReadPlan* out);

}  // namespace jsfs::client
