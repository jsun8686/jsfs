#include "meta_access.h"

#include <cstring>

#include "layout.h"
#include "layout_codec.h"

namespace jsfs::meta {

namespace {

constexpr uint64_t kProbeSize = 256;

}  // namespace

MetaStore::MetaStore(pool::IPoolBackend* backend, uint64_t fsid) : backend_(backend), fsid_(fsid) {}

Status MetaStore::Init(MetaAllocator* allocator, uint32_t staging_blocks)
{
    if (allocator == nullptr || staging_blocks == 0) {
        return Status::Error(Code::Einval, "invalid metastore init params");
    }
    allocator_ = allocator;
    for (uint32_t i = 0; i < staging_blocks; ++i) {
        Gva gva;
        Status s = allocator->AllocBlock(4096, &gva);
        if (s.IsError()) {
            return s;
        }
        pool::LocalView view;
        s = backend_->GvaToLocalPtr(gva, &view);
        if (s.IsError()) {
            return s;
        }
        staging_.push_back({gva, view.ptr});
    }
    return Status::Ok();
}

pool::IPoolBackend* MetaStore::backend() const noexcept
{
    return backend_;
}

uint64_t MetaStore::fsid() const noexcept
{
    return fsid_;
}

Status MetaStore::NextStaging(Gva* gva, void** ptr) const
{
    if (staging_.empty()) {
        return Status::Error(Code::Internal, "staging not initialized");
    }
    const Staging& s = staging_[next_staging_ % staging_.size()];
    next_staging_ += 1;
    *gva = s.gva;
    *ptr = s.ptr;
    return Status::Ok();
}

Status MetaStore::ReadRange(Gva from, void* out, uint64_t size) const
{
    pool::LocalView local;
    Status s = backend_->GvaToLocalPtr(from, &local);
    if (s.IsOk()) {
        std::memcpy(out, local.ptr, size);
        return Status::Ok();
    }
    Gva staging_gva;
    void* staging_ptr = nullptr;
    s = NextStaging(&staging_gva, &staging_ptr);
    if (s.IsError()) {
        return s;
    }
    s = backend_->Copy(from, staging_gva, size, 0);
    if (s.IsError()) {
        return s;
    }
    std::memcpy(out, staging_ptr, size);
    return Status::Ok();
}

Status MetaStore::WriteRange(Gva to, const void* raw, uint64_t size)
{
    pool::LocalView local;
    Status s = backend_->GvaToLocalPtr(to, &local);
    if (s.IsOk()) {
        std::memcpy(local.ptr, raw, size);
        return Status::Ok();
    }
    Gva staging_gva;
    void* staging_ptr = nullptr;
    s = NextStaging(&staging_gva, &staging_ptr);
    if (s.IsError()) {
        return s;
    }
    std::memcpy(staging_ptr, raw, size);
    return backend_->Copy(staging_gva, to, size, 0);
}

Status MetaStore::ReadBlock(Gva block, void* out4096) const
{
    return ReadRange(block, out4096, 4096);
}

Status MetaStore::ReadPage(Gva page, void* out16384) const
{
    return ReadRange(page, out16384, 16384);
}

Status MetaStore::ProbeHead(Gva block, BlockHead* out, bool* header_crc_ok) const
{
    uint8_t head[kProbeSize];
    Status s = ReadRange(block, head, sizeof(head));
    if (s.IsError()) {
        return s;
    }
    const MetaBlockView view(head);
    out->generation = view.generation();
    out->sequence = view.sequence();
    out->version_field = view.version_field();
    *header_crc_ok = view.HeaderCrcOk();
    return Status::Ok();
}

Status MetaStore::WriteBlock(Gva block, const void* raw4096)
{
    return WriteRange(block, raw4096, 4096);
}

Status MetaStore::WritePage(Gva page, const void* raw16384)
{
    return WriteRange(page, raw16384, 16384);
}

Status MetaStore::CreateBlock(uint32_t record_type, Gva parent, uint32_t mode, uint32_t uid,
                               uint32_t gid, Gva* out)
{
    if (out == nullptr) {
        return Status::Error(Code::Einval, "out is null");
    }
    Gva gva;
    Status s = allocator_->AllocBlock(4096, &gva);
    if (s.IsError()) {
        return s;
    }
    MetaBuf buf;
    std::memset(buf.data, 0, sizeof(buf.data));
    MetaBlockView view(buf.data);
    jsfs::PutU32Le(buf.data + kOfsMagic, kMagic);
    jsfs::PutU32Le(buf.data + kOfsFormatVersion, kFormatVersion);
    view.set_record_type(record_type);
    view.set_self_gva(gva);
    view.set_fsid(fsid_);
    view.set_generation(1);
    view.set_sequence(1);
    view.set_mode(mode);
    view.set_uid(uid);
    view.set_gid(gid);
    view.set_nlink(1);
    view.set_parent_gva(parent);
    view.set_version_field(1);
    view.set_inline_count(0);
    view.set_session_refs(0);
    view.RecomputeCrc();
    s = WriteBlock(gva, buf.data);
    if (s.IsError()) {
        return s;
    }
    *out = gva;
    return Status::Ok();
}

}  // namespace jsfs::meta
