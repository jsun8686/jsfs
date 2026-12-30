#include "shm_pool_backend.h"

#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstring>

#include "poold_client.h"

namespace jsfs::pool {

namespace {

constexpr uint32_t kMagic = 0x3150534Au;
constexpr uint32_t kVersion = 1;
constexpr uint64_t k2M = 2ull * 1024ull * 1024ull;
constexpr uint64_t kHeaderSize = 0x1000;
constexpr uint64_t kHostGvaBase = 0x280000000000ull;
constexpr uint64_t kDeviceGvaBase = 0x100000000000ull;

struct PoolHeader {
    uint32_t magic;
    uint32_t version;
    uint64_t fsid;
    uint32_t world_size;
    uint32_t reserved;
    uint64_t max_dram_size;
    uint64_t max_hbm_size;
    uint64_t sequence;
};

static_assert(sizeof(PoolHeader) <= kHeaderSize);

uint64_t AlignUp(uint64_t value, uint64_t alignment) noexcept
{
    return (value + alignment - 1) / alignment * alignment;
}

}  // namespace

ShmPoolBackend::ShmPoolBackend() = default;

ShmPoolBackend::~ShmPoolBackend()
{
    if (joined_) {
        Shutdown();
    }
}

Status ShmPoolBackend::Join(const PoolConfig& config)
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

    world_ = config.world_size;
    rank_ = config.rank_id;
    fsid_ = config.fsid;
    max_dram_ = config.max_dram_size;
    max_hbm_ = config.max_hbm_size;
    poold_ = config.poold;

    char name[80];
    std::snprintf(name, sizeof(name), "jsfs_shm_%016llx", static_cast<unsigned long long>(fsid_));
    const std::string dir = config.data_dir.empty() ? std::string("/dev/shm") : config.data_dir;
    path_ = dir + "/" + name;

    fd_ = ::open(path_.c_str(), O_RDWR | O_CREAT, 0666);
    if (fd_ < 0) {
        return Status::Error(Code::Eio, "open pool file failed: " + path_);
    }

    const uint64_t meta_end = kHeaderSize + 2ull * world_ * 8ull;
    host_file_base_ = AlignUp(meta_end, k2M);
    device_file_base_ = host_file_base_ + world_ * max_dram_;
    map_size_ = static_cast<size_t>(device_file_base_ + world_ * max_hbm_);

    if (::ftruncate(fd_, static_cast<off_t>(map_size_)) != 0) {
        ::close(fd_);
        fd_ = -1;
        return Status::Error(Code::Eio, "ftruncate pool file failed");
    }

    void* map = ::mmap(nullptr, map_size_, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, 0);
    if (map == MAP_FAILED) {
        ::close(fd_);
        fd_ = -1;
        return Status::Error(Code::Eio, "mmap pool file failed");
    }
    map_ = map;

    auto* header = static_cast<PoolHeader*>(map_);
    if (header->magic != kMagic) {
        header->magic = kMagic;
        header->version = kVersion;
        header->fsid = fsid_;
        header->world_size = world_;
        header->reserved = 0;
        header->max_dram_size = max_dram_;
        header->max_hbm_size = max_hbm_;
        header->sequence = 1;
        std::atomic_thread_fence(std::memory_order_seq_cst);
    } else if (header->fsid != fsid_ || header->world_size != world_ ||
               header->max_dram_size != max_dram_ || header->max_hbm_size != max_hbm_) {
        ::munmap(map_, map_size_);
        map_ = nullptr;
        map_size_ = 0;
        ::close(fd_);
        fd_ = -1;
        return Status::Error(Code::Einval, "pool param mismatch with existing file");
    }

    joined_ = true;
    return Status::Ok();
}

Status ShmPoolBackend::Allocate(uint64_t size, Media media, GvaInfo* out)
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

Status ShmPoolBackend::Decode(Gva gva, Endpoint* out) const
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

uint64_t ShmPoolBackend::SlotSize(const Endpoint& ep) const noexcept
{
    return ep.device ? max_hbm_ : max_dram_;
}

uint64_t ShmPoolBackend::FileOffset(const Endpoint& ep) const noexcept
{
    const uint64_t base = ep.device ? device_file_base_ : host_file_base_;
    return base + static_cast<uint64_t>(ep.rank) * SlotSize(ep) + ep.offset;
}

Status ShmPoolBackend::GvaToLocalPtr(Gva gva, LocalView* out)
{
    if (out == nullptr) {
        return Status::Error(Code::Einval, "out is null");
    }
    Endpoint ep;
    Status s = Decode(gva, &ep);
    if (s.IsError()) {
        return s;
    }
    if (ep.rank != rank_) {
        return Status::Error(Code::Einval, "gva is not in local slot");
    }
    out->ptr = static_cast<char*>(map_) + FileOffset(ep);
    out->rank = ep.rank;
    return Status::Ok();
}

Status ShmPoolBackend::CopyRaw(uint64_t src, uint64_t dst, uint64_t size)
{
    Endpoint se;
    Endpoint de;
    Status s = Decode(Gva::From(src), &se);
    if (s.IsError()) {
        return s;
    }
    s = Decode(Gva::From(dst), &de);
    if (s.IsError()) {
        return s;
    }
    if (size == 0 || se.offset + size > SlotSize(se) || de.offset + size > SlotSize(de)) {
        return Status::Error(Code::Einval, "copy range out of slot bounds");
    }
    const void* sp = static_cast<const char*>(map_) + FileOffset(se);
    void* dp = static_cast<char*>(map_) + FileOffset(de);
    std::memcpy(dp, sp, size);
    return Status::Ok();
}

Status ShmPoolBackend::Copy(Gva src, Gva dst, uint64_t size, uint32_t flags)
{
    (void)flags;
    if (!joined_) {
        return Status::Error(Code::Einval, "not joined");
    }
    return CopyRaw(src.Value(), dst.Value(), size);
}

Status ShmPoolBackend::BatchCopy(const HostBatchDesc& batch)
{
    if (!joined_) {
        return Status::Error(Code::Einval, "not joined");
    }
    if (batch.count == 0 || batch.src == nullptr || batch.dst == nullptr || batch.sizes == nullptr) {
        return Status::Error(Code::Einval, "invalid batch desc");
    }
    for (uint32_t i = 0; i < batch.count; ++i) {
        Status s = CopyRaw(batch.src[i], batch.dst[i], batch.sizes[i]);
        if (s.IsError()) {
            return s;
        }
    }
    return Status::Ok();
}

Status ShmPoolBackend::ResolveEnd(uint64_t addr, uint32_t type, uint64_t size, void** out)
{
    if (type == static_cast<uint32_t>(AddrType::kHost)) {
        if (addr == 0) {
            return Status::Error(Code::Einval, "null host address");
        }
        *out = reinterpret_cast<void*>(addr);
        return Status::Ok();
    }
    if (type == static_cast<uint32_t>(AddrType::kDevice)) {
        return Status::Error(Code::Enodev, "device address not supported on posix_shm backend");
    }
    Endpoint ep;
    Status s = Decode(Gva::From(addr), &ep);
    if (s.IsError()) {
        return s;
    }
    if (size == 0 || ep.offset + size > SlotSize(ep)) {
        return Status::Error(Code::Einval, "range out of slot bounds");
    }
    *out = static_cast<char*>(map_) + FileOffset(ep);
    return Status::Ok();
}

Status ShmPoolBackend::DeviceBatchCopy(const DeviceBatchDesc& batch, void* stream)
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
        const void* sp = nullptr;
        void* dp = nullptr;
        Status s = ResolveEnd(batch.sources[i], batch.src_type, batch.data_sizes[i],
                               const_cast<void**>(&sp));
        if (s.IsError()) {
            return s;
        }
        s = ResolveEnd(batch.destinations[i], batch.dst_type, batch.data_sizes[i], &dp);
        if (s.IsError()) {
            return s;
        }
        std::memcpy(dp, sp, static_cast<size_t>(batch.data_sizes[i]));
    }
    return Status::Ok();
}

Status ShmPoolBackend::RegisterBuffer(void* ptr, uint64_t size, AddrType type)
{
    if (ptr == nullptr || size == 0) {
        return Status::Error(Code::Einval, "invalid buffer");
    }
    if (type == AddrType::kDevice) {
        return Status::Error(Code::Enodev, "device buffer not supported on posix_shm backend");
    }
    return Status::Ok();
}

Status ShmPoolBackend::UnregisterBuffer(void* ptr)
{
    (void)ptr;
    return Status::Ok();
}

Status ShmPoolBackend::Wait()
{
    return joined_ ? Status::Ok() : Status::Error(Code::Einval, "not joined");
}

Status ShmPoolBackend::Shutdown()
{
    if (map_ != nullptr) {
        ::munmap(map_, map_size_);
        map_ = nullptr;
        map_size_ = 0;
    }
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
    joined_ = false;
    world_ = 0;
    rank_ = 0;
    fsid_ = 0;
    max_dram_ = 0;
    max_hbm_ = 0;
    host_file_base_ = 0;
    device_file_base_ = 0;
    path_.clear();
    return Status::Ok();
}

}  // namespace jsfs::pool
