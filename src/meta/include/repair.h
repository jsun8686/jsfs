#pragma once

#include <cstdint>
#include <set>
#include <vector>

#include "gva.h"
#include "meta_access.h"
#include "status.h"

namespace jsfs::meta {

struct RepairReport {
    uint64_t blocks_scanned = 0;
    uint64_t pages_scanned = 0;
    uint64_t blocks_bad = 0;
    uint64_t pages_bad = 0;
    std::vector<Gva> bad_addresses;
};

Status RepairScan(MetaStore& store, Gva root, RepairReport* report);

}  // namespace jsfs::meta
