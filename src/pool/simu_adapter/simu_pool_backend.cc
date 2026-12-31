#include "simu_pool_backend.h"

#include <cstring>

#include "poold_client.h"

namespace jsfs::pool {

namespace {

constexpr uint64_t k2M = 2ull * 1024ull * 1024ull;
constexpr uint64_t kHostGvaBase = 0x280000000000ull;
constexpr uint64_t kDeviceGvaBase = 0x100000000000ull;
constexpr uint64_t kRangeLimit = 16ull * 1024ull * 1024ull;

}  // namespace

SimuPoolBackend::SimuPoolBackend() = default;

SimuPoolBackend::~SimuPoolBackend()
{
    if (joined_) {
        Shutdown();
    }
}

Status SimuPoolBackend::Join(const PoolConfig& config)
{
    if (joined_) {
        return Status::Error(Code::Ebusy, "backend already joined");
    }
    if (config.world_size == 0 || config.rank_id >= config.world_size) {
        return Status::Error(Code::Einval, "invalid world_size/rank_id");
    }
    if (config.max_dram_size == 0 || config.max_dram_size % k2M != 0) {
        return Status::Error(Code::Einval, "max_dram_size must be 2M aligned");
    }
    if (config.max_hbm_size != 0 && config.max_hbm_size % k2M != 0) {
        return Status::Error(Code::Einval, "max_hbm_size must be 2M aligned");
    }
    if (config.poold == nullptr) {
        return Status::Error(Code::Enodev, "poold required for simu backend");
    }

    world_ = config.world_size;
    rank_ = config.rank_id;
    fsid_ = config.fsid;
    max_dram_ = config.max_dram_size;
    max_hbm_ = config.max_hbm_size;
    poold_ = config.poold;
    joined_ = true;
    return Status::Ok();
}

Status SimuPoolBackend::Allocate(uint64_t size, Media media, GvaInfo* out)
{
    if (!joined_) {
        return Status::Error(Code::Einval, "not joined");
    }
    if (out == nullptr || size == 0 || size % k2M != 0) {
        return Status::Error(Code::Einval, "size must be non-zero 2M aligned");
    }
    if (poold_ == nullptr) {
        return Status::Error(Code::Enodev, "poold required for allocation");
    }
    return poold_->Alloc(media, size, out);
}

Status SimuPoolBackend::Decode(Gva gva, Endpoint* out) const
{
    const uint64_t value = gva.Value();
    if (!joined_ || value == 0) {
        return Status::Error(Code::Einval, "invalid gva");
    }
    if (value >= kHostGvaBase) {
        const uint64_t rel = value - kHostGvaBase;
        if (rel >= world_ * max_dram_) {
            return Status::Error(Code::Einval, "gva out of host window");
        }
        out->device = false;
        out->rank = static_cast<uint32_t>(rel / max_dram_);
        out->offset = rel % max_dram_;
        return Status::Ok();
    }
    if (value >= kDeviceGvaBase && max_hbm_ != 0) {
        const uint64_t rel = value - kDeviceGvaBase;
        if (rel >= world_ * max_hbm_) {
            return Status::Error(Code::Einval, "gva out of device window");
        }
        out->device = true;
        out->rank = static_cast<uint32_t>(rel / max_hbm_);
        out->offset = rel % max_hbm_;
        return Status::Ok();
    }
    return Status::Error(Code::Einval, "gva outside pool bands");
}

uint64_t SimuPoolBackend::SlotSize(const Endpoint& ep) const noexcept
{
    return ep.device ? max_hbm_ : max_dram_;
}

Status SimuPoolBackend::CheckRange(const Endpoint& ep, uint64_t size) const
{
    if (size == 0 || size > kRangeLimit || ep.offset + size > SlotSize(ep)) {
        return Status::Error(Code::Einval, "invalid range");
    }
    return Status::Ok();
}

Status SimuPoolBackend::ReadRange(Gva gva, void* local, uint64_t size)
{
    if (!joined_) {
        return Status::Error(Code::Einval, "not joined");
    }
    if (local == nullptr) {
        return Status::Error(Code::Einval, "local buffer is null");
    }
    Endpoint ep;
    Status s = Decode(gva, &ep);
    if (s.IsError()) {
        return s;
    }
    s = CheckRange(ep, size);
    if (s.IsError()) {
        return s;
    }
    return poold_->ReadRange(gva, local, size);
}

Status SimuPoolBackend::WriteRange(Gva gva, const void* local, uint64_t size)
{
    if (!joined_) {
        return Status::Error(Code::Einval, "not joined");
    }
    if (local == nullptr) {
        return Status::Error(Code::Einval, "local buffer is null");
    }
    Endpoint ep;
    Status s = Decode(gva, &ep);
    if (s.IsError()) {
        return s;
    }
    s = CheckRange(ep, size);
    if (s.IsError()) {
        return s;
    }
    return poold_->WriteRange(gva, local, size);
}

Status SimuPoolBackend::ResolveUserPtr(uint64_t addr, uint32_t type, void** out) const
{
    if (type == static_cast<uint32_t>(AddrType::kHost)) {
        if (addr == 0) {
            return Status::Error(Code::Einval, "null host address");
        }
        *out = reinterpret_cast<void*>(addr);
        return Status::Ok();
    }
    if (type == static_cast<uint32_t>(AddrType::kDevice)) {
        return Status::Error(Code::Enodev, "device address not supported on simu backend");
    }
    return Status::Error(Code::Einval, "segment address must resolve to pool gva");
}

Status SimuPoolBackend::DeviceBatchCopy(const DeviceBatchDesc& batch, void* stream)
{
    (void)stream;
    if (!joined_) {
        return Status::Error(Code::Einval, "not joined");
    }
    if (batch.batch_size == 0 || batch.sources == nullptr || batch.destinations == nullptr ||
        batch.data_sizes == nullptr) {
        return Status::Error(Code::Einval, "invalid device batch desc");
    }

    for (uint32_t i = 0; i < batch.batch_size; ++i) {
        const uint64_t size = batch.data_sizes[i];
        if (size == 0 || size > kRangeLimit) {
            return Status::Error(Code::Einval, "invalid segment size");
        }
        const bool src_user =
            batch.src_type != static_cast<uint32_t>(AddrType::kGva);
        const bool dst_user =
            batch.dst_type != static_cast<uint32_t>(AddrType::kGva);
        if (src_user && dst_user) {
            void* sp = nullptr;
            void* dp = nullptr;
            Status s = ResolveUserPtr(batch.sources[i], batch.src_type, &sp);
            if (s.IsError()) {
                return s;
            }
            s = ResolveUserPtr(batch.destinations[i], batch.dst_type, &dp);
            if (s.IsError()) {
                return s;
            }
            std::memcpy(dp, sp, static_cast<size_t>(size));
        } else if (src_user && !dst_user) {
            void* sp = nullptr;
            Status s = ResolveUserPtr(batch.sources[i], batch.src_type, &sp);
            if (s.IsError()) {
                return s;
            }
            s = WriteRange(Gva::From(batch.destinations[i]), sp, size);
            if (s.IsError()) {
                return s;
            }
        } else if (!src_user && dst_user) {
            void* dp = nullptr;
            Status s = ResolveUserPtr(batch.destinations[i], batch.dst_type, &dp);
            if (s.IsError()) {
                return s;
            }
            s = ReadRange(Gva::From(batch.sources[i]), dp, size);
            if (s.IsError()) {
                return s;
            }
        } else {
            std::vector<uint8_t> staging(static_cast<size_t>(size));
            Status s = ReadRange(Gva::From(batch.sources[i]), staging.data(), size);
            if (s.IsError()) {
                return s;
            }
            s = WriteRange(Gva::From(batch.destinations[i]), staging.data(), size);
            if (s.IsError()) {
                return s;
            }
        }
    }
    return Status::Ok();
}

Status SimuPoolBackend::RegisterBuffer(void* ptr, uint64_t size, AddrType type)
{
    if (ptr == nullptr || size == 0) {
        return Status::Error(Code::Einval, "invalid buffer");
    }
    if (type == AddrType::kDevice) {
        return Status::Error(Code::Enodev, "device buffer not supported on simu backend");
    }
    return Status::Ok();
}

Status SimuPoolBackend::UnregisterBuffer(void* ptr)
{
    (void)ptr;
    return Status::Ok();
}

Status SimuPoolBackend::Wait()
{
    return joined_ ? Status::Ok() : Status::Error(Code::Einval, "not joined");
}

Status SimuPoolBackend::Shutdown()
{
    joined_ = false;
    world_ = 0;
    rank_ = 0;
    fsid_ = 0;
    max_dram_ = 0;
    max_hbm_ = 0;
    poold_ = nullptr;
    return Status::Ok();
}

}  // namespace jsfs::pool
