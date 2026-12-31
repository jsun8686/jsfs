#include "inode_cache.h"

#include <chrono>
#include <cstring>

#include "layout.h"

namespace jsfs::daemon {

namespace {

uint64_t NowMs()
{
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
}

void LoadSummary(const uint8_t* raw, AttrSummary* out)
{
    const meta::MetaBlockView view(raw);
    out->record_type = view.record_type();
    out->mode = view.mode();
    out->uid = view.uid();
    out->gid = view.gid();
    out->nlink = view.nlink();
    out->size = view.size();
    out->atime = view.atime();
    out->mtime = view.mtime();
    out->ctime = view.ctime();
    out->generation = view.generation();
    out->sequence = view.sequence();
    out->version_field = view.version_field();
}

}  // namespace

InodeCache::InodeCache(meta::MetaStore* store, pool::IPoolBackend* backend,
                       meta::DirTree* dir_tree, const Options& options)
    : store_(store), backend_(backend), dir_tree_(dir_tree), options_(options) {}

bool InodeCache::IsLocal(Gva ino) const
{
    uint8_t head[256];
    return backend_->ReadRange(ino, head, sizeof(head)).IsOk();
}

Status InodeCache::ProbeVersion(Gva ino, uint64_t* version) const
{
    meta::BlockHead head;
    bool crc_ok = true;
    Status s = store_->ProbeHead(ino, &head, &crc_ok);
    if (s.IsError()) {
        return s;
    }
    if (!crc_ok) {
        return Status::Error(Code::Eio, "metablock crc mismatch");
    }
    *version = head.version_field;
    return Status::Ok();
}

Status InodeCache::LoadAttr(Gva ino, AttrSummary* out) const
{
    meta::MetaBuf buf;
    Status s = store_->ReadBlock(ino, buf.data);
    if (s.IsError()) {
        return s;
    }
    const meta::MetaBlockView view(buf.data);
    if (!view.HeaderCrcOk()) {
        return Status::Error(Code::Eio, "metablock crc mismatch");
    }
    LoadSummary(buf.data, out);
    return Status::Ok();
}

Status InodeCache::LoadDentry(Gva dir, std::string_view name, bool* exists,
                              meta::DirEntryModel* out, uint64_t* dir_version) const
{
    Status s = dir_tree_->Lookup(dir, name, out);
    *exists = s.IsOk();
    if (s.IsError() && s.code() != Code::Enoent) {
        return s;
    }
    return ProbeVersion(dir, dir_version);
}

Status InodeCache::GetAttr(Gva ino, AttrSummary* out, bool* from_cache)
{
    if (out == nullptr || from_cache == nullptr) {
        return Status::Error(Code::Einval, "invalid args");
    }
    const uint64_t now = NowMs();
    std::lock_guard<std::mutex> guard(mutex_);
    auto it = attrs_.find(ino.Value());
    if (it != attrs_.end()) {
        AttrEntry& entry = it->second;
        const bool must_probe = options_.strict || entry.local || now >= entry.expire_ms;
        if (must_probe) {
            meta::BlockHead head;
            bool crc_ok = true;
            Status s = store_->ProbeHead(ino, &head, &crc_ok);
            if (s.IsError()) {
                return s;
            }
            if (!crc_ok) {
                return Status::Error(Code::Eio, "metablock crc mismatch");
            }
            if (head.generation == entry.summary.generation &&
                head.sequence == entry.summary.sequence &&
                head.version_field == entry.summary.version_field) {
                entry.expire_ms = now + options_.ttl_ms;
                *out = entry.summary;
                *from_cache = true;
                return Status::Ok();
            }
        } else {
            *out = entry.summary;
            *from_cache = true;
            return Status::Ok();
        }
        AttrSummary loaded;
        Status s = LoadAttr(ino, &loaded);
        if (s.IsError()) {
            attrs_.erase(it);
            return s;
        }
        entry.summary = loaded;
        entry.expire_ms = now + options_.ttl_ms;
        entry.local = IsLocal(ino);
        *out = loaded;
        *from_cache = false;
        return Status::Ok();
    }
    AttrSummary loaded;
    Status s = LoadAttr(ino, &loaded);
    if (s.IsError()) {
        return s;
    }
    AttrEntry entry;
    entry.summary = loaded;
    entry.local = IsLocal(ino);
    entry.expire_ms = now + options_.ttl_ms;
    attrs_.emplace(ino.Value(), entry);
    *out = loaded;
    *from_cache = false;
    return Status::Ok();
}

Status InodeCache::Lookup(Gva dir, std::string_view name, bool* exists, meta::DirEntryModel* out,
                          bool* from_cache)
{
    if (exists == nullptr || out == nullptr || from_cache == nullptr) {
        return Status::Error(Code::Einval, "invalid args");
    }
    const uint64_t now = NowMs();
    std::lock_guard<std::mutex> guard(mutex_);
    auto dit = dentries_.find(dir.Value());
    if (dit != dentries_.end()) {
        auto pit = dit->second.positive.find(std::string(name));
        if (pit != dit->second.positive.end()) {
            DentryEntry& entry = pit->second;
            const bool must_probe = options_.strict || entry.local || now >= entry.expire_ms;
            if (!must_probe) {
                *exists = true;
                *out = entry.model;
                *from_cache = true;
                return Status::Ok();
            }
            uint64_t version = 0;
            Status s = ProbeVersion(dir, &version);
            if (s.IsError()) {
                return s;
            }
            if (version == entry.dir_version) {
                entry.expire_ms = now + options_.ttl_ms;
                *exists = true;
                *out = entry.model;
                *from_cache = true;
                return Status::Ok();
            }
            dit->second.positive.erase(pit);
            dit->second.negative.erase(std::string(name));
        } else {
            auto nit = dit->second.negative.find(std::string(name));
            if (nit != dit->second.negative.end()) {
                const uint64_t neg_expire = nit->second;
                if (now < neg_expire && !options_.strict) {
                    *exists = false;
                    *from_cache = true;
                    return Status::Ok();
                }
                dit->second.negative.erase(nit);
            }
        }
    }

    bool real_exists = false;
    meta::DirEntryModel model;
    uint64_t dir_version = 0;
    Status s = LoadDentry(dir, name, &real_exists, &model, &dir_version);
    if (s.IsError()) {
        return s;
    }
    DirEntrySet& set = dentries_[dir.Value()];
    if (real_exists) {
        DentryEntry entry;
        entry.model = model;
        entry.dir_version = dir_version;
        entry.local = IsLocal(dir);
        entry.expire_ms = now + options_.ttl_ms;
        set.positive[model.name] = entry;
        set.negative.erase(model.name);
        *out = model;
    } else {
        set.negative[std::string(name)] = now + options_.negative_ttl_ms;
    }
    *exists = real_exists;
    *from_cache = false;
    return Status::Ok();
}

void InodeCache::InvalidateAttr(Gva ino)
{
    std::lock_guard<std::mutex> guard(mutex_);
    attrs_.erase(ino.Value());
}

void InodeCache::InvalidateDentry(Gva dir, std::string_view name)
{
    std::lock_guard<std::mutex> guard(mutex_);
    auto dit = dentries_.find(dir.Value());
    if (dit == dentries_.end()) {
        return;
    }
    dit->second.positive.erase(std::string(name));
    dit->second.negative.erase(std::string(name));
}

void InodeCache::InvalidateDir(Gva dir)
{
    std::lock_guard<std::mutex> guard(mutex_);
    dentries_.erase(dir.Value());
}

}  // namespace jsfs::daemon
