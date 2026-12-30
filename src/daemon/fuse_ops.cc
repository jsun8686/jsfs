#include "fuse_ops.h"

#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/types.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "daemon_core.h"
#include "data_host.h"
#include "inode_cache.h"
#include "layout.h"
#include "lock.h"
#include "store_client.h"

namespace jsfs::daemon {

namespace {

constexpr uint32_t kNameMax = meta::kNameInlineMax;
constexpr uint32_t kMetaLockRetries = 40;
constexpr uint32_t kMetaLockRetryBaseUs = 1000;
constexpr uint32_t kMetaLockRetryJitterUs = 7000;
constexpr uint32_t kMetaLockTtlMs = 5000;

uint64_t NowMs()
{
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
}

uint64_t NowNs()
{
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(now).count());
}

int ToErrno(const Status& s)
{
    if (s.IsOk()) {
        return 0;
    }
    switch (s.code()) {
        case Code::Estale:
            return ESTALE;
        case Code::EpermWrite:
            return EPERM;
        case Code::Enospc:
            return ENOSPC;
        case Code::Etimedout:
            return ETIMEDOUT;
        case Code::Eagain:
            return EAGAIN;
        case Code::Enodev:
            return ENODEV;
        case Code::Ebusy:
            return EBUSY;
        case Code::Eexists:
            return EEXIST;
        case Code::Enoent:
            return ENOENT;
        case Code::Enotdir:
            return ENOTDIR;
        case Code::Einval:
            return EINVAL;
        default:
            return EIO;
    }
}

void ReplyErr(fuse_req_t req, const Status& s)
{
    fuse_reply_err(req, ToErrno(s));
}

void FillStat(DaemonCore* core, const AttrSummary& attr, uint64_t ino, struct stat* st)
{
    std::memset(st, 0, sizeof(*st));
    st->st_ino = ino;
    st->st_dev = static_cast<dev_t>(core->super().fsid ^ 0x5A5A5A5A);
    switch (attr.record_type) {
        case meta::kRecordDir:
            st->st_mode = S_IFDIR | (attr.mode & 07777);
            break;
        case meta::kRecordSymlink:
            st->st_mode = S_IFLNK | 0777;
            break;
        default:
            st->st_mode = S_IFREG | (attr.mode & 07777);
            break;
    }
    st->st_nlink = attr.nlink;
    st->st_uid = attr.uid;
    st->st_gid = attr.gid;
    st->st_size = attr.size;
    st->st_atim.tv_sec = static_cast<time_t>(attr.atime / 1000000000ull);
    st->st_atim.tv_nsec = static_cast<long>(attr.atime % 1000000000ull);
    st->st_mtim.tv_sec = static_cast<time_t>(attr.mtime / 1000000000ull);
    st->st_mtim.tv_nsec = static_cast<long>(attr.mtime % 1000000000ull);
    st->st_ctim.tv_sec = static_cast<time_t>(attr.ctime / 1000000000ull);
    st->st_ctim.tv_nsec = static_cast<long>(attr.ctime % 1000000000ull);
    st->st_blksize = 4096;
    st->st_blocks = (attr.size + 511) / 512;
}

void ReplyEntry(fuse_req_t req, DaemonCore* core, Gva child, uint64_t child_gen,
                const AttrSummary& attr)
{
    struct stat st;
    FillStat(core, attr, core->ToKernelIno(child), &st);
    struct fuse_entry_param e;
    std::memset(&e, 0, sizeof(e));
    e.ino = st.st_ino;
    e.generation = child_gen;
    e.attr = st;
    e.entry_timeout = core->TimeoutSec();
    e.attr_timeout = core->TimeoutSec();
    fuse_reply_entry(req, &e);
}

Status ReadBlockForMutate(DaemonCore* core, Gva ino, meta::MetaBuf* buf, uint32_t* record_type)
{
    Status s = core->store()->ReadBlock(ino, buf->data);
    if (s.IsError()) {
        return s;
    }
    const meta::MetaBlockView view(buf->data);
    if (!view.HeaderCrcOk()) {
        return Status::Error(Code::Eio, "metablock crc mismatch");
    }
    if (view.record_type() == meta::kRecordInvalid) {
        return Status::Error(Code::Einval, "invalid record");
    }
    *record_type = view.record_type();
    return Status::Ok();
}

Status StoreBlock(DaemonCore* core, Gva ino, meta::MetaBuf* buf)
{
    meta::MetaBlockView view(buf->data);
    view.set_ctime(NowNs());
    view.set_sequence(view.sequence() + 1);
    view.RecomputeCrc();
    Status s = core->store()->WriteBlock(ino, buf->data);
    if (s.IsError()) {
        return s;
    }
    core->cache()->InvalidateAttr(ino);
    return Status::Ok();
}

Status AttrDirect(DaemonCore* core, Gva ino, AttrSummary* out)
{
    meta::MetaBuf buf;
    uint32_t type = 0;
    Status s = ReadBlockForMutate(core, ino, &buf, &type);
    if (s.IsError()) {
        return s;
    }
    const meta::MetaBlockView view(buf.data);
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
    return Status::Ok();
}

Status CheckDirWrite(const AttrSummary& dir, const fuse_ctx* ctx)
{
    if (ctx->uid == 0) {
        return Status::Ok();
    }
    uint32_t bits = 0;
    if (ctx->uid == dir.uid) {
        bits |= (dir.mode & 0700) >> 6;
    }
    if (ctx->gid == dir.gid) {
        bits |= (dir.mode & 0070) >> 3;
    }
    bits |= dir.mode & 0007;
    if ((bits & 02) == 0) {
        return Status::Error(Code::EpermWrite, "directory not writable");
    }
    return Status::Ok();
}

class MetaLockGuard {
public:
    MetaLockGuard(DaemonCore* core, Gva ino) : store_(core->control_store())
    {
        if (store_ == nullptr) {
            return;
        }
        control::LockService locks(store_);
        for (uint32_t attempt = 0; attempt < kMetaLockRetries; ++attempt) {
            Status s = locks.Acquire(core->fsid(), ino.Value(), control::LockMode::Excl,
                                     kMetaLockTtlMs, &handle_);
            if (s.IsOk()) {
                return;
            }
            if (s.code() != Code::Ebusy) {
                status_ = s;
                return;
            }
            usleep(kMetaLockRetryBaseUs + (attempt * 137u) % kMetaLockRetryJitterUs);
        }
        status_ = Status::Error(Code::Eagain, "meta lock busy");
    }

    ~MetaLockGuard()
    {
        if (handle_ != nullptr) {
            control::LockService locks(store_);
            (void)locks.Release(std::move(handle_));
        }
    }

    MetaLockGuard(const MetaLockGuard&) = delete;
    MetaLockGuard& operator=(const MetaLockGuard&) = delete;

    const Status& status() const
    {
        return status_;
    }

private:
    control::StoreClient* store_ = nullptr;
    std::unique_ptr<control::LockHandle> handle_;
    Status status_;
};

Status BumpParentNlink(DaemonCore* core, Gva dir, int delta)
{
    meta::MetaBuf buf;
    uint32_t type = 0;
    Status s = ReadBlockForMutate(core, dir, &buf, &type);
    if (s.IsError()) {
        return s;
    }
    if (type != meta::kRecordDir) {
        return Status::Error(Code::Einval, "not a directory");
    }
    meta::MetaBlockView view(buf.data);
    view.set_nlink(static_cast<uint32_t>(view.nlink() + delta));
    return StoreBlock(core, dir, &buf);
}

Status RemoveChild(DaemonCore* core, Gva parent, Gva child, uint32_t child_type)
{
    (void)parent;
    if (child_type == meta::kRecordFile) {
        std::vector<std::pair<Gva, uint64_t>> freed;
        Status s = core->extent_tree()->Truncate(child, 0, NowNs(), &freed);
        if (s.IsError()) {
            return s;
        }
        for (const auto& item : freed) {
            core->allocator()->Free(item.first, item.second, core->DataQuarantineMs(), NowMs());
        }
    } else if (child_type == meta::kRecordDir) {
        meta::MetaBuf buf;
        uint32_t type = 0;
        Status s = ReadBlockForMutate(core, child, &buf, &type);
        if (s.IsError()) {
            return s;
        }
        const meta::MetaBlockView view(buf.data);
        Gva page = view.payload_gva();
        while (!page.IsZero()) {
            core->allocator()->Free(page, 16384, core->DataQuarantineMs(), NowMs());
            meta::PageBuf page_buf;
            s = core->store()->ReadPage(page, page_buf.data);
            if (s.IsError()) {
                break;
            }
            page = meta::PageView(page_buf.data).next_gva();
        }
    }
    core->allocator()->Free(child, 4096, meta::MetaAllocator::kPermanent, NowMs());
    return Status::Ok();
}

void JsInit(void* userdata, struct fuse_conn_info* conn)
{
    (void)userdata;
    (void)conn;
}

void JsDestroy(void* userdata)
{
    (void)userdata;
}

void JsLookup(fuse_req_t req, fuse_ino_t parent, const char* name)
{
    auto* core = static_cast<DaemonCore*>(fuse_req_userdata(req));
    if (std::strlen(name) > kNameMax) {
        fuse_reply_err(req, ENAMETOOLONG);
        return;
    }
    const Gva dir = core->ResolveIno(parent);
    bool exists = false;
    meta::DirEntryModel entry;
    bool from_cache = false;
    Status s = core->cache()->Lookup(dir, name, &exists, &entry, &from_cache);
    if (s.IsError()) {
        ReplyErr(req, s);
        return;
    }
    if (!exists) {
        struct fuse_entry_param e;
        std::memset(&e, 0, sizeof(e));
        e.attr_timeout = core->NegativeTimeoutSec();
        e.entry_timeout = core->NegativeTimeoutSec();
        fuse_reply_entry(req, &e);
        return;
    }
    AttrSummary attr;
    s = core->cache()->GetAttr(entry.child_gva, &attr, &from_cache);
    if (s.IsError()) {
        ReplyErr(req, s);
        return;
    }
    ReplyEntry(req, core, entry.child_gva, entry.child_gen, attr);
}

void JsGetattr(fuse_req_t req, fuse_ino_t ino, struct fuse_file_info* fi)
{
    (void)fi;
    auto* core = static_cast<DaemonCore*>(fuse_req_userdata(req));
    const Gva gva = core->ResolveIno(ino);
    AttrSummary attr;
    bool from_cache = false;
    const Status s = core->cache()->GetAttr(gva, &attr, &from_cache);
    if (s.IsError()) {
        ReplyErr(req, s);
        return;
    }
    struct stat st;
    FillStat(core, attr, core->ToKernelIno(gva), &st);
    fuse_reply_attr(req, &st, core->TimeoutSec());
}

void JsSetattr(fuse_req_t req, fuse_ino_t ino, struct stat* attr, int to_set,
               struct fuse_file_info* fi)
{
    (void)fi;
    auto* core = static_cast<DaemonCore*>(fuse_req_userdata(req));
    const Gva gva = core->ResolveIno(ino);
    MetaLockGuard lock(core, gva);
    if (lock.status().IsError()) {
        ReplyErr(req, lock.status());
        return;
    }
    if ((to_set & FUSE_SET_ATTR_SIZE) != 0) {
        Status s = core->data()->Truncate(gva, static_cast<uint64_t>(attr->st_size), NowMs(),
                                          core->DataQuarantineMs());
        if (s.IsError()) {
            ReplyErr(req, s);
            return;
        }
    }
    meta::MetaBuf buf;
    uint32_t type = 0;
    Status s = ReadBlockForMutate(core, gva, &buf, &type);
    if (s.IsError()) {
        ReplyErr(req, s);
        return;
    }
    meta::MetaBlockView view(buf.data);
    if ((to_set & FUSE_SET_ATTR_MODE) != 0) {
        view.set_mode(attr->st_mode & 07777);
    }
    if ((to_set & FUSE_SET_ATTR_UID) != 0) {
        view.set_uid(attr->st_uid);
    }
    if ((to_set & FUSE_SET_ATTR_GID) != 0) {
        view.set_gid(attr->st_gid);
    }
    const uint64_t atime_ns = (to_set & FUSE_SET_ATTR_ATIME_NOW) != 0
                                  ? NowNs()
                                  : static_cast<uint64_t>(attr->st_atim.tv_sec) * 1000000000ull +
                                        static_cast<uint64_t>(attr->st_atim.tv_nsec);
    const uint64_t mtime_ns = (to_set & FUSE_SET_ATTR_MTIME_NOW) != 0
                                  ? NowNs()
                                  : static_cast<uint64_t>(attr->st_mtim.tv_sec) * 1000000000ull +
                                        static_cast<uint64_t>(attr->st_mtim.tv_nsec);
    if ((to_set & FUSE_SET_ATTR_ATIME) != 0 || (to_set & FUSE_SET_ATTR_ATIME_NOW) != 0) {
        view.set_atime(atime_ns);
    }
    if ((to_set & FUSE_SET_ATTR_MTIME) != 0 || (to_set & FUSE_SET_ATTR_MTIME_NOW) != 0) {
        view.set_mtime(mtime_ns);
    }
    s = StoreBlock(core, gva, &buf);
    if (s.IsError()) {
        ReplyErr(req, s);
        return;
    }
    AttrSummary fresh;
    s = AttrDirect(core, gva, &fresh);
    if (s.IsError()) {
        ReplyErr(req, s);
        return;
    }
    struct stat st;
    FillStat(core, fresh, core->ToKernelIno(gva), &st);
    fuse_reply_attr(req, &st, core->TimeoutSec());
}

Status CreateChild(DaemonCore* core, fuse_req_t req, fuse_ino_t parent, const char* name,
                   uint32_t record_type, uint32_t mode, Gva* out)
{
    const fuse_ctx* ctx = fuse_req_ctx(req);
    const Gva dir = core->ResolveIno(parent);
    MetaLockGuard lock(core, dir);
    if (lock.status().IsError()) {
        return lock.status();
    }
    AttrSummary dir_attr;
    bool from_cache = false;
    Status s = core->cache()->GetAttr(dir, &dir_attr, &from_cache);
    if (s.IsError()) {
        return s;
    }
    if (dir_attr.record_type != meta::kRecordDir) {
        return Status::Error(Code::Enotdir, "parent not a directory");
    }
    s = CheckDirWrite(dir_attr, ctx);
    if (s.IsError()) {
        return s;
    }
    s = core->store()->CreateBlock(record_type, dir, mode & 07777, ctx->uid, ctx->gid, out);
    if (s.IsError()) {
        return s;
    }
    if (record_type == meta::kRecordDir) {
        meta::MetaBuf buf;
        uint32_t type = 0;
        s = ReadBlockForMutate(core, *out, &buf, &type);
        if (s.IsError()) {
            return s;
        }
        meta::MetaBlockView view(buf.data);
        view.set_nlink(2);
        s = StoreBlock(core, *out, &buf);
        if (s.IsError()) {
            return s;
        }
    }
    meta::DirEntryModel entry;
    entry.name = name;
    entry.child_gva = *out;
    entry.child_gen = 1;
    entry.type = static_cast<uint8_t>(record_type);
    s = core->dir_tree()->Insert(dir, entry);
    if (s.IsError()) {
        core->allocator()->Free(*out, 4096, meta::MetaAllocator::kPermanent, NowMs());
        return s;
    }
    core->cache()->InvalidateDentry(dir, name);
    core->cache()->InvalidateAttr(dir);
    if (record_type == meta::kRecordDir) {
        s = BumpParentNlink(core, dir, 1);
        if (s.IsError()) {
            return s;
        }
    }
    return Status::Ok();
}

void JsMknod(fuse_req_t req, fuse_ino_t parent, const char* name, mode_t mode, dev_t rdev)
{
    (void)rdev;
    auto* core = static_cast<DaemonCore*>(fuse_req_userdata(req));
    if ((mode & S_IFMT) != 0 && (mode & S_IFMT) != S_IFREG) {
        fuse_reply_err(req, EPERM);
        return;
    }
    if (std::strlen(name) > kNameMax) {
        fuse_reply_err(req, ENAMETOOLONG);
        return;
    }
    Gva child;
    Status s = CreateChild(core, req, parent, name, meta::kRecordFile, mode, &child);
    if (s.IsError()) {
        ReplyErr(req, s);
        return;
    }
    AttrSummary attr;
    s = AttrDirect(core, child, &attr);
    if (s.IsError()) {
        ReplyErr(req, s);
        return;
    }
    ReplyEntry(req, core, child, 1, attr);
}

void JsMkdir(fuse_req_t req, fuse_ino_t parent, const char* name, mode_t mode)
{
    auto* core = static_cast<DaemonCore*>(fuse_req_userdata(req));
    if (std::strlen(name) > kNameMax) {
        fuse_reply_err(req, ENAMETOOLONG);
        return;
    }
    Gva child;
    Status s = CreateChild(core, req, parent, name, meta::kRecordDir, mode, &child);
    if (s.IsError()) {
        ReplyErr(req, s);
        return;
    }
    AttrSummary attr;
    s = AttrDirect(core, child, &attr);
    if (s.IsError()) {
        ReplyErr(req, s);
        return;
    }
    ReplyEntry(req, core, child, 1, attr);
}

void JsCreate(fuse_req_t req, fuse_ino_t parent, const char* name, mode_t mode,
              struct fuse_file_info* fi)
{
    auto* core = static_cast<DaemonCore*>(fuse_req_userdata(req));
    if (std::strlen(name) > kNameMax) {
        fuse_reply_err(req, ENAMETOOLONG);
        return;
    }
    Gva child;
    Status s = CreateChild(core, req, parent, name, meta::kRecordFile, mode, &child);
    if (s.IsError()) {
        ReplyErr(req, s);
        return;
    }
    AttrSummary attr;
    s = AttrDirect(core, child, &attr);
    if (s.IsError()) {
        ReplyErr(req, s);
        return;
    }
    fi->direct_io = 1;
    struct stat st;
    FillStat(core, attr, core->ToKernelIno(child), &st);
    struct fuse_entry_param e;
    std::memset(&e, 0, sizeof(e));
    e.ino = st.st_ino;
    e.generation = 1;
    e.attr = st;
    e.entry_timeout = core->TimeoutSec();
    e.attr_timeout = core->TimeoutSec();
    fuse_reply_create(req, &e, fi);
}

void JsUnlink(fuse_req_t req, fuse_ino_t parent, const char* name)
{
    auto* core = static_cast<DaemonCore*>(fuse_req_userdata(req));
    const Gva dir = core->ResolveIno(parent);
    MetaLockGuard lock(core, dir);
    if (lock.status().IsError()) {
        ReplyErr(req, lock.status());
        return;
    }
    meta::DirEntryModel entry;
    Status s = core->dir_tree()->Lookup(dir, name, &entry);
    if (s.IsError()) {
        ReplyErr(req, s);
        return;
    }
    AttrSummary child_attr;
    s = AttrDirect(core, entry.child_gva, &child_attr);
    if (s.IsError()) {
        ReplyErr(req, s);
        return;
    }
    if (child_attr.record_type == meta::kRecordDir) {
        fuse_reply_err(req, EISDIR);
        return;
    }
    s = RemoveChild(core, dir, entry.child_gva, child_attr.record_type);
    if (s.IsError()) {
        ReplyErr(req, s);
        return;
    }
    s = core->dir_tree()->Remove(dir, name);
    if (s.IsError()) {
        ReplyErr(req, s);
        return;
    }
    core->cache()->InvalidateDentry(dir, name);
    core->cache()->InvalidateAttr(entry.child_gva);
    fuse_reply_err(req, 0);
}

void JsRmdir(fuse_req_t req, fuse_ino_t parent, const char* name)
{
    auto* core = static_cast<DaemonCore*>(fuse_req_userdata(req));
    const Gva dir = core->ResolveIno(parent);
    MetaLockGuard lock(core, dir);
    if (lock.status().IsError()) {
        ReplyErr(req, lock.status());
        return;
    }
    meta::DirEntryModel entry;
    Status s = core->dir_tree()->Lookup(dir, name, &entry);
    if (s.IsError()) {
        ReplyErr(req, s);
        return;
    }
    AttrSummary child_attr;
    s = AttrDirect(core, entry.child_gva, &child_attr);
    if (s.IsError()) {
        ReplyErr(req, s);
        return;
    }
    if (child_attr.record_type != meta::kRecordDir) {
        fuse_reply_err(req, ENOTDIR);
        return;
    }
    std::vector<meta::DirEntryModel> batch;
    uint64_t next = 0;
    s = core->dir_tree()->ReadDir(entry.child_gva, 0, &batch, 1, &next);
    if (s.IsError()) {
        ReplyErr(req, s);
        return;
    }
    if (!batch.empty()) {
        fuse_reply_err(req, ENOTEMPTY);
        return;
    }
    s = RemoveChild(core, dir, entry.child_gva, meta::kRecordDir);
    if (s.IsError()) {
        ReplyErr(req, s);
        return;
    }
    s = core->dir_tree()->Remove(dir, name);
    if (s.IsError()) {
        ReplyErr(req, s);
        return;
    }
    s = BumpParentNlink(core, dir, -1);
    if (s.IsError()) {
        ReplyErr(req, s);
        return;
    }
    core->cache()->InvalidateDentry(dir, name);
    core->cache()->InvalidateAttr(entry.child_gva);
    core->cache()->InvalidateAttr(dir);
    fuse_reply_err(req, 0);
}

void JsSymlink(fuse_req_t req, const char* link, fuse_ino_t parent, const char* name)
{
    auto* core = static_cast<DaemonCore*>(fuse_req_userdata(req));
    if (std::strlen(name) > kNameMax || std::strlen(link) > meta::kInlinePayloadSize) {
        fuse_reply_err(req, ENAMETOOLONG);
        return;
    }
    Gva child;
    Status s = CreateChild(core, req, parent, name, meta::kRecordSymlink, 0777, &child);
    if (s.IsError()) {
        ReplyErr(req, s);
        return;
    }
    meta::MetaBuf buf;
    uint32_t type = 0;
    s = ReadBlockForMutate(core, child, &buf, &type);
    if (s.IsError()) {
        ReplyErr(req, s);
        return;
    }
    meta::MetaBlockView view(buf.data);
    const size_t len = std::strlen(link);
    std::memset(buf.data + meta::kOfsInlinePayload, 0, meta::kInlinePayloadSize);
    std::memcpy(buf.data + meta::kOfsInlinePayload, link, len);
    view.set_inline_count(static_cast<uint32_t>(len));
    s = StoreBlock(core, child, &buf);
    if (s.IsError()) {
        ReplyErr(req, s);
        return;
    }
    AttrSummary attr;
    s = AttrDirect(core, child, &attr);
    if (s.IsError()) {
        ReplyErr(req, s);
        return;
    }
    ReplyEntry(req, core, child, 1, attr);
}

void JsReadlink(fuse_req_t req, fuse_ino_t ino)
{
    auto* core = static_cast<DaemonCore*>(fuse_req_userdata(req));
    const Gva gva = core->ResolveIno(ino);
    meta::MetaBuf buf;
    uint32_t type = 0;
    Status s = ReadBlockForMutate(core, gva, &buf, &type);
    if (s.IsError()) {
        ReplyErr(req, s);
        return;
    }
    if (type != meta::kRecordSymlink) {
        fuse_reply_err(req, EINVAL);
        return;
    }
    const meta::MetaBlockView view(buf.data);
    const uint32_t len = std::min<uint32_t>(view.inline_count(), meta::kInlinePayloadSize);
    char target[4096];
    std::memset(target, 0, sizeof(target));
    std::memcpy(target, buf.data + meta::kOfsInlinePayload, len);
    fuse_reply_readlink(req, target);
}

void JsRename(fuse_req_t req, fuse_ino_t parent, const char* name, fuse_ino_t newparent,
              const char* newname, unsigned int flags)
{
    auto* core = static_cast<DaemonCore*>(fuse_req_userdata(req));
    if ((flags & RENAME_EXCHANGE) != 0) {
        fuse_reply_err(req, EINVAL);
        return;
    }
    if (std::strlen(newname) > kNameMax) {
        fuse_reply_err(req, ENAMETOOLONG);
        return;
    }
    const Gva old_dir = core->ResolveIno(parent);
    const Gva new_dir = core->ResolveIno(newparent);
    const Gva lock_first = old_dir.Value() <= new_dir.Value() ? old_dir : new_dir;
    const Gva lock_second = old_dir.Value() <= new_dir.Value() ? new_dir : old_dir;
    MetaLockGuard lock_a(core, lock_first);
    if (lock_a.status().IsError()) {
        ReplyErr(req, lock_a.status());
        return;
    }
    std::unique_ptr<MetaLockGuard> lock_b;
    if (lock_second != lock_first) {
        lock_b.reset(new MetaLockGuard(core, lock_second));
        if (lock_b->status().IsError()) {
            ReplyErr(req, lock_b->status());
            return;
        }
    }
    meta::DirEntryModel old_entry;
    Status s = core->dir_tree()->Lookup(old_dir, name, &old_entry);
    if (s.IsError()) {
        ReplyErr(req, s);
        return;
    }
    AttrSummary child_attr;
    s = AttrDirect(core, old_entry.child_gva, &child_attr);
    if (s.IsError()) {
        ReplyErr(req, s);
        return;
    }

    meta::DirEntryModel target_entry;
    s = core->dir_tree()->Lookup(new_dir, newname, &target_entry);
    if (s.IsOk()) {
        if ((flags & RENAME_NOREPLACE) != 0) {
            fuse_reply_err(req, EEXIST);
            return;
        }
        AttrSummary target_attr;
        s = AttrDirect(core, target_entry.child_gva, &target_attr);
        if (s.IsError()) {
            ReplyErr(req, s);
            return;
        }
        if (child_attr.record_type != target_attr.record_type) {
            fuse_reply_err(req, child_attr.record_type == meta::kRecordDir ? ENOTDIR : EISDIR);
            return;
        }
        if (target_attr.record_type == meta::kRecordDir) {
            std::vector<meta::DirEntryModel> batch;
            uint64_t next = 0;
            s = core->dir_tree()->ReadDir(target_entry.child_gva, 0, &batch, 1, &next);
            if (s.IsError()) {
                ReplyErr(req, s);
                return;
            }
            if (!batch.empty()) {
                fuse_reply_err(req, ENOTEMPTY);
                return;
            }
        }
        s = RemoveChild(core, new_dir, target_entry.child_gva, target_attr.record_type);
        if (s.IsError()) {
            ReplyErr(req, s);
            return;
        }
        s = core->dir_tree()->Remove(new_dir, newname);
        if (s.IsError()) {
            ReplyErr(req, s);
            return;
        }
        core->cache()->InvalidateDentry(new_dir, newname);
        core->cache()->InvalidateAttr(target_entry.child_gva);
    } else if (s.code() != Code::Enoent) {
        ReplyErr(req, s);
        return;
    }

    meta::DirEntryModel new_entry;
    new_entry.name = newname;
    new_entry.child_gva = old_entry.child_gva;
    new_entry.child_gen = old_entry.child_gen;
    new_entry.type = old_entry.type;
    s = core->dir_tree()->Insert(new_dir, new_entry);
    if (s.IsError()) {
        ReplyErr(req, s);
        return;
    }
    s = core->dir_tree()->Remove(old_dir, name);
    if (s.IsError()) {
        ReplyErr(req, s);
        return;
    }

    if (old_dir != new_dir) {
        meta::MetaBuf buf;
        uint32_t type = 0;
        s = ReadBlockForMutate(core, old_entry.child_gva, &buf, &type);
        if (s.IsError()) {
            ReplyErr(req, s);
            return;
        }
        meta::MetaBlockView view(buf.data);
        view.set_parent_gva(new_dir);
        s = StoreBlock(core, old_entry.child_gva, &buf);
        if (s.IsError()) {
            ReplyErr(req, s);
            return;
        }
        if (child_attr.record_type == meta::kRecordDir) {
            s = BumpParentNlink(core, old_dir, -1);
            if (s.IsError()) {
                ReplyErr(req, s);
                return;
            }
            s = BumpParentNlink(core, new_dir, 1);
            if (s.IsError()) {
                ReplyErr(req, s);
                return;
            }
        }
    }
    core->cache()->InvalidateDentry(old_dir, name);
    core->cache()->InvalidateDentry(new_dir, newname);
    core->cache()->InvalidateAttr(old_entry.child_gva);
    fuse_reply_err(req, 0);
}

void JsOpen(fuse_req_t req, fuse_ino_t ino, struct fuse_file_info* fi)
{
    auto* core = static_cast<DaemonCore*>(fuse_req_userdata(req));
    const Gva gva = core->ResolveIno(ino);
    AttrSummary attr;
    bool from_cache = false;
    Status s = core->cache()->GetAttr(gva, &attr, &from_cache);
    if (s.IsError()) {
        ReplyErr(req, s);
        return;
    }
    if (attr.record_type != meta::kRecordFile) {
        fuse_reply_err(req, EISDIR);
        return;
    }
    fi->direct_io = 1;
    fuse_reply_open(req, fi);
}

void JsOpendir(fuse_req_t req, fuse_ino_t ino, struct fuse_file_info* fi)
{
    auto* core = static_cast<DaemonCore*>(fuse_req_userdata(req));
    const Gva gva = core->ResolveIno(ino);
    AttrSummary attr;
    bool from_cache = false;
    Status s = core->cache()->GetAttr(gva, &attr, &from_cache);
    if (s.IsError()) {
        ReplyErr(req, s);
        return;
    }
    if (attr.record_type != meta::kRecordDir) {
        fuse_reply_err(req, ENOTDIR);
        return;
    }
    fuse_reply_open(req, fi);
}

void JsRead(fuse_req_t req, fuse_ino_t ino, size_t size, off_t off, struct fuse_file_info* fi)
{
    (void)fi;
    auto* core = static_cast<DaemonCore*>(fuse_req_userdata(req));
    const Gva gva = core->ResolveIno(ino);
    std::vector<uint8_t> data;
    Status s = core->data()->Read(gva, static_cast<uint64_t>(off), size, &data);
    if (s.IsError()) {
        ReplyErr(req, s);
        return;
    }
    fuse_reply_buf(req, reinterpret_cast<const char*>(data.data()), data.size());
}

void JsWrite(fuse_req_t req, fuse_ino_t ino, const char* buf, size_t size, off_t off,
            struct fuse_file_info* fi)
{
    (void)fi;
    auto* core = static_cast<DaemonCore*>(fuse_req_userdata(req));
    const Gva gva = core->ResolveIno(ino);
    uint64_t written = 0;
    Status s = core->data()->Write(gva, static_cast<uint64_t>(off), buf, size, &written);
    if (s.IsError()) {
        ReplyErr(req, s);
        return;
    }
    core->NotifyDataChanged(gva.Value());
    fuse_reply_write(req, static_cast<size_t>(written));
}

void JsReaddir(fuse_req_t req, fuse_ino_t ino, size_t size, off_t off, struct fuse_file_info* fi)
{
    (void)fi;
    auto* core = static_cast<DaemonCore*>(fuse_req_userdata(req));
    const Gva dir = core->ResolveIno(ino);
    std::vector<char> buffer(size);
    size_t used = 0;
    uint64_t cursor = static_cast<uint64_t>(off);
    bool retry_zero = off != 0;
    bool done = false;
    while (used < size && !done) {
        std::vector<meta::DirEntryModel> batch;
        uint64_t next = 0;
        Status s = core->dir_tree()->ReadDir(dir, cursor, &batch, 1, &next);
        if (s.IsError() && s.code() == Code::Eagain && retry_zero) {
            cursor = 0;
            retry_zero = false;
            used = 0;
            continue;
        }
        if (s.IsError()) {
            ReplyErr(req, s);
            return;
        }
        if (batch.empty()) {
            done = true;
            break;
        }
        const meta::DirEntryModel& entry = batch.front();
        struct stat st;
        std::memset(&st, 0, sizeof(st));
        st.st_ino = core->ToKernelIno(entry.child_gva);
        switch (entry.type) {
            case meta::kRecordDir:
                st.st_mode = S_IFDIR;
                break;
            case meta::kRecordSymlink:
                st.st_mode = S_IFLNK;
                break;
            default:
                st.st_mode = S_IFREG;
                break;
        }
        const size_t advance = fuse_add_direntry(req, buffer.data() + used, size - used,
                                                 entry.name.c_str(), &st,
                                                 static_cast<off_t>(next));
        if (advance == 0) {
            break;
        }
        used += advance;
        if (next == 0) {
            done = true;
        } else {
            cursor = next;
        }
    }
    fuse_reply_buf(req, buffer.data(), used);
}

void JsFlush(fuse_req_t req, fuse_ino_t ino, struct fuse_file_info* fi)
{
    (void)ino;
    (void)fi;
    fuse_reply_err(req, 0);
}

void JsRelease(fuse_req_t req, fuse_ino_t ino, struct fuse_file_info* fi)
{
    (void)ino;
    (void)fi;
    fuse_reply_err(req, 0);
}

void JsReleasedir(fuse_req_t req, fuse_ino_t ino, struct fuse_file_info* fi)
{
    (void)ino;
    (void)fi;
    fuse_reply_err(req, 0);
}

void JsFsync(fuse_req_t req, fuse_ino_t ino, int datasync, struct fuse_file_info* fi)
{
    (void)ino;
    (void)datasync;
    (void)fi;
    fuse_reply_err(req, 0);
}

void JsStatfs(fuse_req_t req, fuse_ino_t ino)
{
    (void)ino;
    auto* core = static_cast<DaemonCore*>(fuse_req_userdata(req));
    struct statvfs st;
    std::memset(&st, 0, sizeof(st));
    st.f_bsize = 4096;
    st.f_frsize = 4096;
    const uint64_t total = core->super().max_dram_size * core->super().world_size;
    st.f_blocks = total / meta::kChunkSize;
    st.f_bfree = st.f_blocks;
    st.f_bavail = st.f_blocks;
    st.f_namemax = kNameMax;
    fuse_reply_statfs(req, &st);
}

}  // namespace

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
const struct fuse_lowlevel_ops* GetFuseOps()
{
    static const struct fuse_lowlevel_ops ops = {
        .init = JsInit,
        .destroy = JsDestroy,
        .lookup = JsLookup,
        .getattr = JsGetattr,
        .setattr = JsSetattr,
        .readlink = JsReadlink,
        .mknod = JsMknod,
        .mkdir = JsMkdir,
        .unlink = JsUnlink,
        .rmdir = JsRmdir,
        .symlink = JsSymlink,
        .rename = JsRename,
        .open = JsOpen,
        .read = JsRead,
        .write = JsWrite,
        .flush = JsFlush,
        .release = JsRelease,
        .fsync = JsFsync,
        .opendir = JsOpendir,
        .readdir = JsReaddir,
        .releasedir = JsReleasedir,
        .statfs = JsStatfs,
        .create = JsCreate,
    };
    return &ops;
}
#pragma GCC diagnostic pop

}  // namespace jsfs::daemon
