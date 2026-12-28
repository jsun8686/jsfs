#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "allocator.h"
#include "gva.h"
#include "layout.h"
#include "meta_access.h"
#include "status.h"

namespace jsfs::meta {

class DirTree {
public:
    DirTree(MetaStore* store, MetaAllocator* allocator);

    Status Lookup(Gva dir, std::string_view name, DirEntryModel* out);
    Status Insert(Gva dir, const DirEntryModel& entry);
    Status Remove(Gva dir, std::string_view name);
    Status ReadDir(Gva dir, uint64_t cookie, std::vector<DirEntryModel>* out, uint32_t limit,
                   uint64_t* next_cookie);

private:
    struct SlotPos {
        bool found = false;
        bool inline_region = false;
        uint32_t index = 0;
        Gva page;
    };

    Status FindInBlock(const MetaBuf& buf, std::string_view name, SlotPos* pos,
                       DirEntryModel* out) const;
    Status WalkPages(Gva dir, std::string_view name, SlotPos* pos, DirEntryModel* out) const;
    Status AppendPage(Gva dir, MetaBuf* buf, Gva* new_page);
    Status BumpVersion(MetaBuf* buf);

    MetaStore* store_;
    MetaAllocator* allocator_;
};

}  // namespace jsfs::meta
