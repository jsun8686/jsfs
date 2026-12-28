#include "allocator.h"

#include <algorithm>

namespace jsfs::meta {

MetaAllocator::MetaAllocator(pool::IPoolBackend* backend) : backend_(backend) {}

Status MetaAllocator::Init()
{
    if (backend_ == nullptr) {
        return Status::Error(Code::Einval, "backend is null");
    }
    return Status::Ok();
}

Status MetaAllocator::Grow()
{
    pool::GvaInfo slice;
    Status s = backend_->Allocate(kSliceSize, pool::Media::HOST, &slice);
    if (s.IsError()) {
        return s;
    }
    slices_.push_back({slice.gva, slice.size, 0});
    return Status::Ok();
}

Status MetaAllocator::AllocBlock(uint64_t size, Gva* out)
{
    if (out == nullptr || size == 0 || size % 4096 != 0 || size > kSliceSize) {
        return Status::Error(Code::Einval, "invalid block size");
    }
    auto it = freemap_.find(size);
    if (it != freemap_.end()) {
        *out = it->second;
        freemap_.erase(it);
        return Status::Ok();
    }
    for (Slice& slice : slices_) {
        const uint64_t aligned = (slice.used + size - 1) / size * size;
        if (aligned + size <= slice.size) {
            slice.used = aligned + size;
            *out = slice.gva + aligned;
            return Status::Ok();
        }
    }
    Status s = Grow();
    if (s.IsError()) {
        return s;
    }
    Slice& slice = slices_.back();
    slice.used = size;
    *out = slice.gva;
    return Status::Ok();
}

Status MetaAllocator::AllocData(uint64_t bytes, pool::GvaInfo* out)
{
    if (out == nullptr || bytes == 0) {
        return Status::Error(Code::Einval, "invalid data size");
    }
    const uint64_t aligned = (bytes + kSliceSize - 1) / kSliceSize * kSliceSize;
    auto it = freemap_.find(aligned);
    if (it != freemap_.end()) {
        const Gva gva = it->second;
        freemap_.erase(it);
        out->gva = gva;
        out->owner_rank = 0;
        out->size = aligned;
        return Status::Ok();
    }
    return backend_->Allocate(aligned, pool::Media::HOST, out);
}

Status MetaAllocator::Free(Gva gva, uint64_t size, uint64_t ttl_ms, uint64_t now_ms)
{
    if (size == 0) {
        return Status::Error(Code::Einval, "invalid free size");
    }
    const uint64_t expire = ttl_ms == kPermanent ? kPermanent : now_ms + ttl_ms;
    quarantine_.push_back({gva, size, expire});
    return Status::Ok();
}

Status MetaAllocator::Tick(uint64_t now_ms)
{
    std::vector<Quarantine> remaining;
    remaining.reserve(quarantine_.size());
    for (const Quarantine& q : quarantine_) {
        if (q.expire_ms == kPermanent || q.expire_ms > now_ms) {
            remaining.push_back(q);
        } else {
            freemap_.insert({q.size, q.gva});
        }
    }
    quarantine_.swap(remaining);
    return Status::Ok();
}

uint64_t MetaAllocator::slice_count() const noexcept
{
    return slices_.size();
}

uint64_t MetaAllocator::quarantined_count() const noexcept
{
    return quarantine_.size();
}

uint64_t MetaAllocator::free_count() const noexcept
{
    return freemap_.size();
}

}  // namespace jsfs::meta
