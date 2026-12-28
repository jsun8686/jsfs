#pragma once

#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>

#include "dir_tree.h"
#include "gva.h"
#include "meta_access.h"
#include "pool_backend.h"
#include "status.h"

namespace jsfs::daemon {

struct AttrSummary {
    uint32_t record_type = 0;
    uint32_t mode = 0;
    uint32_t uid = 0;
    uint32_t gid = 0;
    uint32_t nlink = 1;
    uint64_t size = 0;
    uint64_t atime = 0;
    uint64_t mtime = 0;
    uint64_t ctime = 0;
    uint64_t generation = 0;
    uint64_t sequence = 0;
    uint64_t version_field = 0;
};

class InodeCache {
public:
    struct Options {
        uint64_t ttl_ms = 1000;
        uint64_t negative_ttl_ms = 250;
        bool strict = false;
    };

    InodeCache(meta::MetaStore* store, pool::IPoolBackend* backend, meta::DirTree* dir_tree,
               const Options& options);

    Status GetAttr(Gva ino, AttrSummary* out, bool* from_cache);
    Status Lookup(Gva dir, std::string_view name, bool* exists, meta::DirEntryModel* out,
                  bool* from_cache);

    void InvalidateAttr(Gva ino);
    void InvalidateDentry(Gva dir, std::string_view name);
    void InvalidateDir(Gva dir);

private:
    struct AttrEntry {
        AttrSummary summary;
        bool local = false;
        uint64_t expire_ms = 0;
    };

    struct DentryEntry {
        meta::DirEntryModel model;
        uint64_t dir_version = 0;
        bool local = false;
        uint64_t expire_ms = 0;
    };

    struct DirEntrySet {
        std::unordered_map<std::string, DentryEntry> positive;
        std::unordered_map<std::string, uint64_t> negative;
    };

    bool IsLocal(Gva ino) const;
    Status ProbeVersion(Gva ino, uint64_t* version) const;
    Status LoadAttr(Gva ino, AttrSummary* out) const;
    Status LoadDentry(Gva dir, std::string_view name, bool* exists, meta::DirEntryModel* out,
                      uint64_t* dir_version) const;

    meta::MetaStore* store_;
    pool::IPoolBackend* backend_;
    meta::DirTree* dir_tree_;
    Options options_;
    std::mutex mutex_;
    std::unordered_map<uint64_t, AttrEntry> attrs_;
    std::unordered_map<uint64_t, DirEntrySet> dentries_;
};

}  // namespace jsfs::daemon
