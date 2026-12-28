#pragma once

#include "gva.h"
#include "layout.h"
#include "meta_access.h"
#include "status.h"

namespace jsfs::meta {

struct SuperblockLocation {
    Gva record_a;
    Gva record_b;
};

Status SuperblockFormat(MetaStore& store, const SuperblockData& data, const SuperblockLocation& loc,
                        SuperblockData* out);

Status SuperblockCommit(MetaStore& store, const SuperblockLocation& loc, SuperblockData* io);

Status SuperblockLoad(MetaStore& store, const SuperblockLocation& loc, SuperblockData* out);

}  // namespace jsfs::meta
