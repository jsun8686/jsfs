#include "mf_pool_backend.h"

#include "poold_client.h"

#include "log.h"

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <unordered_map>

#include "device_wheel.h"

namespace jsfs::pool {

namespace {

constexpr uint32_t kMagic = 0x4D46504Au;
constexpr uint32_t kVersion = 1;
constexpr uint64_t k2M = 2ull * 1024 * 1024;
constexpr uint64_t kPageSize = 0x1000;
constexpr uint64_t kHeaderPage = 0;
constexpr uint64_t kRankMetaPage = 0x1000;
constexpr uint64_t kRankMetaStride = 16;
constexpr uint64_t kStatusBase = 0x2000;
constexpr uint64_t kStatusStride = 0x2000;
constexpr uint64_t kDescDelta = 0x1000;
constexpr uint64_t kHostGvaBase = 0x280000000000ull;
constexpr uint64_t kDeviceGvaBase = 0x100000000000ull;
constexpr size_t kFingerprintCacheLimit = 64;

uint64_t NowNs()
{
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(now).count());
}

uint64_t AlignUp(uint64_t value, uint64_t alignment) noexcept
{
    return (value + alignment - 1) / alignment * alignment;
}

uint64_t GetU64(const void* base, uint64_t offset) noexcept
{
    uint64_t value = 0;
    std::memcpy(&value, static_cast<const char*>(base) + offset, sizeof(value));
    return value;
}

void PutU64(void* base, uint64_t offset, uint64_t value) noexcept
{
    std::memcpy(static_cast<char*>(base) + offset, &value, sizeof(value));
}

uint32_t GetU32(const void* base, uint64_t offset) noexcept
{
    uint32_t value = 0;
    std::memcpy(&value, static_cast<const char*>(base) + offset, sizeof(value));
    return value;
}

void PutU32(void* base, uint64_t offset, uint32_t value) noexcept
{
    std::memcpy(static_cast<char*>(base) + offset, &value, sizeof(value));
}

uint64_t FnvMix(uint64_t hash, const uint64_t* data, uint32_t count)
{
    for (uint32_t i = 0; i < count; ++i) {
        hash ^= data[i];
        hash *= 0x100000001B3ull;
    }
    return hash;
}

struct FileTicket {
    static constexpr uint64_t kSize = 64;
    static constexpr uint64_t kOfsId = 0;
    static constexpr uint64_t kOfsSubmit = 8;
    static constexpr uint64_t kOfsComplete = 16;
    static constexpr uint64_t kOfsSegsTotal = 24;
    static constexpr uint64_t kOfsSegsDone = 28;
    static constexpr uint64_t kOfsSegsFailed = 32;
    static constexpr uint64_t kOfsRoundsTotal = 36;
    static constexpr uint64_t kOfsRoundsDone = 40;
    static constexpr uint64_t kOfsErrorCode = 44;
    static constexpr uint64_t kOfsErrorSeg = 48;
};

}  // namespace

struct MfPoolBackend::Impl {
    std::string path;
    int fd = -1;
    void* map = nullptr;
    uint64_t map_size = 0;
    uint32_t world = 0;
    uint32_t rank = 0;
    uint64_t fsid = 0;
    uint64_t max_dram = 0;
    uint64_t max_hbm = 0;
    uint64_t host_file_base = 0;
    uint64_t device_file_base = 0;
    bool joined = false;
    PooldClient* poold = nullptr;

    std::mutex mutex;
    std::shared_ptr<IRoundExecutor> executor;
    EngineCounters counters{};
    uint64_t inflight = 0;
    uint64_t next_ticket_slot = 0;
    uint64_t last_batch_id = 0;
    std::unique_ptr<DeviceWheel> wheel;

    struct FpEntry {
        std::vector<RoundSegment> plan;
        uint64_t pool_sequence = 0;
    };
    std::unordered_map<uint64_t, FpEntry> fingerprints;

    struct UserBuffer {
        uint64_t size = 0;
        AddrType type = AddrType::kHost;
    };
    std::unordered_map<uint64_t, UserBuffer> user_buffers;

    Status ResolveSegPtr(uint64_t addr, uint32_t type, uint64_t size, void** out)
    {
        if (type == static_cast<uint32_t>(AddrType::kGva)) {
            Endpoint ep;
            Status s = Decode(Gva::From(addr), &ep);
            if (s.IsError()) {
                return s;
            }
            return ResolvePtr(ep, size, addr, out);
        }
        if (type != static_cast<uint32_t>(AddrType::kHost) &&
            type != static_cast<uint32_t>(AddrType::kDevice)) {
            return Status::Error(Code::Einval, "unknown segment address type");
        }
        if (user_buffers.count(addr) == 0) {
            return Status::Error(Code::Einval, "segment address not registered");
        }
        *out = reinterpret_cast<void*>(addr);
        return Status::Ok();
    }

    char* StatusPage() noexcept
    {
        return static_cast<char*>(map) + kStatusBase +
               static_cast<uint64_t>(rank) * kStatusStride;
    }

    void StoreTicket(uint64_t slot, const BatchTicket& ticket)
    {
        char* page = StatusPage();
        const uint64_t base = 0x10 + slot * FileTicket::kSize;
        PutU64(page, base + FileTicket::kOfsId, ticket.batch_id);
        PutU64(page, base + FileTicket::kOfsSubmit, ticket.submit_ns);
        PutU64(page, base + FileTicket::kOfsComplete, ticket.complete_ns);
        PutU32(page, base + FileTicket::kOfsSegsTotal, ticket.segs_total);
        PutU32(page, base + FileTicket::kOfsSegsDone, ticket.segs_done);
        PutU32(page, base + FileTicket::kOfsSegsFailed, ticket.segs_failed);
        PutU32(page, base + FileTicket::kOfsRoundsTotal, ticket.rounds_total);
        PutU32(page, base + FileTicket::kOfsRoundsDone, ticket.rounds_done);
        PutU32(page, base + FileTicket::kOfsErrorCode, ticket.error_code);
        PutU32(page, base + FileTicket::kOfsErrorSeg, ticket.error_seg);
    }

    BatchTicket LoadTicket(uint64_t slot) const
    {
        const char* page = static_cast<const char*>(map) + kStatusBase +
                           static_cast<uint64_t>(rank) * kStatusStride;
        const uint64_t base = 0x10 + slot * FileTicket::kSize;
        BatchTicket ticket;
        ticket.batch_id = GetU64(page, base + FileTicket::kOfsId);
        ticket.submit_ns = GetU64(page, base + FileTicket::kOfsSubmit);
        ticket.complete_ns = GetU64(page, base + FileTicket::kOfsComplete);
        ticket.segs_total = GetU32(page, base + FileTicket::kOfsSegsTotal);
        ticket.segs_done = GetU32(page, base + FileTicket::kOfsSegsDone);
        ticket.segs_failed = GetU32(page, base + FileTicket::kOfsSegsFailed);
        ticket.rounds_total = GetU32(page, base + FileTicket::kOfsRoundsTotal);
        ticket.rounds_done = GetU32(page, base + FileTicket::kOfsRoundsDone);
        ticket.error_code = GetU32(page, base + FileTicket::kOfsErrorCode);
        ticket.error_seg = GetU32(page, base + FileTicket::kOfsErrorSeg);
        return ticket;
    }

    struct Endpoint {
        bool device = false;
        uint32_t rank = 0;
        uint64_t offset = 0;
    };

    Status Decode(Gva gva, Endpoint* out) const
    {
        const uint64_t value = gva.Value();
        if (value >= kHostGvaBase) {
            const uint64_t rel = value - kHostGvaBase;
            const uint64_t rank = rel / max_dram;
            const uint64_t offset = rel % max_dram;
            if (rank >= world) {
                return Status::Error(Code::Einval, "gva rank out of world");
            }
            out->device = false;
            out->rank = static_cast<uint32_t>(rank);
            out->offset = offset;
            return Status::Ok();
        }
        if (value >= kDeviceGvaBase) {
            if (max_hbm == 0) {
                return Status::Error(Code::Enodev, "device window disabled");
            }
            const uint64_t rel = value - kDeviceGvaBase;
            const uint64_t rank = rel / max_hbm;
            const uint64_t offset = rel % max_hbm;
            if (rank >= world) {
                return Status::Error(Code::Einval, "gva rank out of world");
            }
            out->device = true;
            out->rank = static_cast<uint32_t>(rank);
            out->offset = offset;
            return Status::Ok();
        }
        return Status::Error(Code::Einval, "gva outside pool bands");
    }

    uint64_t SlotSize(const Endpoint& ep) const noexcept
    {
        return ep.device ? max_hbm : max_dram;
    }

    uint64_t FileOffset(const Endpoint& ep) const noexcept
    {
        const uint64_t band_base = ep.device ? device_file_base : host_file_base;
        const uint64_t slot = ep.device ? max_hbm : max_dram;
        return band_base + static_cast<uint64_t>(ep.rank) * slot + ep.offset;
    }

    uint64_t EndpointGva(const Endpoint& ep) const noexcept
    {
        const uint64_t base = ep.device ? kDeviceGvaBase : kHostGvaBase;
        const uint64_t slot = ep.device ? max_hbm : max_dram;
        return base + static_cast<uint64_t>(ep.rank) * slot + ep.offset;
    }

    Status ResolvePtr(const Endpoint& ep, uint64_t size, uint64_t gva, void** out)
    {
        if (ep.device) {
            if (wheel == nullptr) {
                return Status::Error(Code::Enodev, "device wheel missing");
            }
            if (ep.rank != rank) {
                return Status::Error(Code::Einval, "device gva not in local arena");
            }
            return wheel->ArenaPtr(Gva::From(gva), out);
        }
        if (ep.offset + size > SlotSize(ep)) {
            return Status::Error(Code::Einval, "range exceeds slot");
        }
        const uint64_t file_offset = FileOffset(ep);
        if (file_offset + size > map_size) {
            return Status::Error(Code::Einval, "range exceeds mapping");
        }
        *out = static_cast<char*>(map) + file_offset;
        return Status::Ok();
    }
};

MfPoolBackend::MfPoolBackend() : impl_(std::make_unique<Impl>()) {}

MfPoolBackend::~MfPoolBackend()
{
    if (impl_->joined) {
        Shutdown();
    }
}

Status MfPoolBackend::Join(const PoolConfig& config)
{
    if (impl_->joined) {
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

    impl_->world = config.world_size;
    impl_->rank = config.rank_id;
    impl_->fsid = config.fsid;
    impl_->max_dram = config.max_dram_size;
    impl_->max_hbm = config.max_hbm_size;

    char name[80];
    std::snprintf(name, sizeof(name), "jsfs_pool_%016llx",
                  static_cast<unsigned long long>(impl_->fsid));
    const std::string dir =
        config.data_dir.empty() ? std::string("/dev/shm") : config.data_dir;
    impl_->path = dir + "/" + name;

    impl_->fd = ::open(impl_->path.c_str(), O_RDWR | O_CREAT, 0666);
    if (impl_->fd < 0) {
        JSFS_LOG_ERROR("mf", "join failed: open %s errno=%d", impl_->path.c_str(), errno);
        return Status::Error(Code::Eio, "open pool file failed: " + impl_->path);
    }

    const uint64_t status_end = kStatusBase + static_cast<uint64_t>(impl_->world) * kStatusStride;
    impl_->host_file_base = AlignUp(status_end, k2M);
    impl_->device_file_base =
        impl_->host_file_base + static_cast<uint64_t>(impl_->world) * impl_->max_dram;

    impl_->poold = config.poold;
    impl_->map_size = static_cast<size_t>(impl_->device_file_base);

    struct stat file_stat = {};
    if (::fstat(impl_->fd, &file_stat) != 0) {
        ::close(impl_->fd);
        impl_->fd = -1;
        JSFS_LOG_ERROR("mf", "join failed: fstat %s errno=%d", impl_->path.c_str(), errno);
        return Status::Error(Code::Eio, "fstat pool file failed");
    }
    if (static_cast<uint64_t>(file_stat.st_size) < impl_->map_size) {
        if (::ftruncate(impl_->fd, static_cast<off_t>(impl_->map_size)) != 0) {
            ::close(impl_->fd);
            impl_->fd = -1;
            JSFS_LOG_ERROR("mf", "join failed: ftruncate %s size=%llu errno=%d", impl_->path.c_str(),
                           static_cast<unsigned long long>(impl_->map_size), errno);
            return Status::Error(Code::Eio, "ftruncate pool file failed");
        }
    }

    void* map = ::mmap(nullptr, impl_->map_size, PROT_READ | PROT_WRITE, MAP_SHARED, impl_->fd, 0);
    if (map == MAP_FAILED) {
        ::close(impl_->fd);
        impl_->fd = -1;
        JSFS_LOG_ERROR("mf", "join failed: mmap %s size=%llu errno=%d", impl_->path.c_str(),
                       static_cast<unsigned long long>(impl_->map_size), errno);
        return Status::Error(Code::Eio, "mmap pool file failed");
    }
    impl_->map = map;

    char* header = static_cast<char*>(impl_->map);
    const uint32_t magic = GetU32(header, 0);
    if (magic != kMagic) {
        PutU32(header, 0, kMagic);
        PutU32(header, 4, kVersion);
        PutU64(header, 8, impl_->fsid);
        PutU32(header, 16, impl_->world);
        PutU32(header, 20, 0);
        PutU64(header, 24, impl_->max_dram);
        PutU64(header, 32, impl_->max_hbm);
        PutU64(header, 40, 1);
        for (uint32_t i = 0; i < impl_->world; ++i) {
            const uint64_t slot = kRankMetaPage + static_cast<uint64_t>(i) * kRankMetaStride;
            reinterpret_cast<std::atomic<uint64_t>*>(header + slot)->store(0,
                                                                           std::memory_order_relaxed);
            reinterpret_cast<std::atomic<uint64_t>*>(header + slot + 8)
                ->store(0, std::memory_order_relaxed);
        }
        std::memset(static_cast<char*>(impl_->map) + kStatusBase, 0,
                    static_cast<size_t>(static_cast<uint64_t>(impl_->world) * kStatusStride));
        std::atomic_thread_fence(std::memory_order_seq_cst);
    } else {
        const uint32_t version = GetU32(header, 4);
        const uint64_t fsid = GetU64(header, 8);
        const uint32_t world = GetU32(header, 16);
        const uint64_t dram = GetU64(header, 24);
        const uint64_t hbm = GetU64(header, 32);
        if (version != kVersion || fsid != impl_->fsid || world != impl_->world ||
            dram != impl_->max_dram || hbm != impl_->max_hbm) {
            ::munmap(impl_->map, impl_->map_size);
            impl_->map = nullptr;
            impl_->map_size = 0;
            ::close(impl_->fd);
            impl_->fd = -1;
            JSFS_LOG_ERROR("mf",
                           "join failed: param mismatch file=(version=%u fsid=%llx world=%u dram=%llu hbm=%llu) "
                           "request=(fsid=%llx world=%u dram=%llu hbm=%llu)",
                           version, static_cast<unsigned long long>(fsid), world,
                           static_cast<unsigned long long>(dram),
                           static_cast<unsigned long long>(hbm),
                           static_cast<unsigned long long>(impl_->fsid), impl_->world,
                           static_cast<unsigned long long>(impl_->max_dram),
                           static_cast<unsigned long long>(impl_->max_hbm));
            return Status::Error(Code::Einval, "pool param mismatch with existing file");
        }
    }

    impl_->joined = true;

    {
        WheelHostConfig wheel_config;
        wheel_config.rank = impl_->rank;
        wheel_config.world = impl_->world;
        wheel_config.host_gva_base = kHostGvaBase;
        wheel_config.slot_size = impl_->max_dram;
        const char* device_id = std::getenv("JSFS_DEVICE_ID");
        if (device_id == nullptr || device_id[0] == '\0') {
            impl_->joined = false;
            ::munmap(impl_->map, impl_->map_size);
            impl_->map = nullptr;
            impl_->map_size = 0;
            ::close(impl_->fd);
            impl_->fd = -1;
            JSFS_LOG_ERROR("mf", "join failed: JSFS_DEVICE_ID required");
            return Status::Error(Code::Einval, "JSFS_DEVICE_ID required");
        }
        wheel_config.device_id = static_cast<int32_t>(std::strtol(device_id, nullptr, 0));
        const char* fatbin = std::getenv("JSFS_MF_FATBIN");
        if (fatbin != nullptr && fatbin[0] != '\0') {
            wheel_config.fatbin = fatbin;
        }
        const char* rt_lib = std::getenv("JSFS_RT_LIB");
        if (rt_lib != nullptr && rt_lib[0] != '\0') {
            wheel_config.rt_lib = rt_lib;
        }
        const char* hcomm_lib = std::getenv("JSFS_HCOMM_LIB");
        if (hcomm_lib != nullptr && hcomm_lib[0] != '\0') {
            wheel_config.hcomm_lib = hcomm_lib;
        }
        const char* eid_conf = std::getenv("JSFS_EID_CONF");
        if (eid_conf != nullptr && eid_conf[0] != '\0') {
            wheel_config.eid_conf = eid_conf;
        }
        const char* block_dim = std::getenv("JSFS_MF_BLOCKDIM");
        if (block_dim != nullptr && block_dim[0] != '\0') {
            wheel_config.block_dim = static_cast<uint32_t>(std::strtoul(block_dim, nullptr, 0));
        }
        if (wheel_config.fatbin.empty()) {
            impl_->joined = false;
            ::munmap(impl_->map, impl_->map_size);
            impl_->map = nullptr;
            impl_->map_size = 0;
            ::close(impl_->fd);
            impl_->fd = -1;
            JSFS_LOG_ERROR("mf", "join failed: JSFS_MF_FATBIN required");
            return Status::Error(Code::Einval, "JSFS_MF_FATBIN required");
        }
        impl_->wheel = std::make_unique<DeviceWheel>();
        Status s = impl_->wheel->Init(wheel_config);
        if (s.IsError()) {
            impl_->wheel.reset();
            impl_->joined = false;
            ::munmap(impl_->map, impl_->map_size);
            impl_->map = nullptr;
            impl_->map_size = 0;
            ::close(impl_->fd);
            impl_->fd = -1;
            JSFS_LOG_ERROR("mf", "join failed: device wheel init: %s", s.message().c_str());
            return Status::Error(Code::Enodev, "device wheel init failed: " + s.message());
        }
        const uint64_t own_slot_offset =
            impl_->host_file_base + static_cast<uint64_t>(impl_->rank) * impl_->max_dram;
        const uint64_t desc_area_offset = kStatusBase + kDescDelta;
        s = impl_->wheel->AttachPool(impl_->map, own_slot_offset, impl_->max_dram,
                                     desc_area_offset, kStatusStride);
        if (s.IsError()) {
            impl_->wheel->Shutdown();
            impl_->wheel.reset();
            impl_->joined = false;
            ::munmap(impl_->map, impl_->map_size);
            impl_->map = nullptr;
            impl_->map_size = 0;
            ::close(impl_->fd);
            impl_->fd = -1;
            JSFS_LOG_ERROR("mf", "join failed: device wheel attach: %s", s.message().c_str());
            return Status::Error(Code::Enodev, "device wheel attach failed: " + s.message());
        }
        impl_->executor = std::shared_ptr<IRoundExecutor>(impl_->wheel.get(), [](DeviceWheel*) {});
    }

    return Status::Ok();
}

Status MfPoolBackend::Allocate(uint64_t size_2m_aligned, Media media, GvaInfo* out)
{
    if (!impl_->joined) {
        return Status::Error(Code::Einval, "not joined");
    }
    if (out == nullptr || size_2m_aligned == 0 || size_2m_aligned % k2M != 0) {
        return Status::Error(Code::Einval, "size must be non-zero 2M aligned");
    }
    if (impl_->poold == nullptr) {
        return Status::Error(Code::Enodev, "poold required for allocation");
    }
    const Status alloc_status = impl_->poold->Alloc(media, size_2m_aligned, out);
    if (alloc_status.IsError()) {
        return alloc_status;
    }

    {
        std::lock_guard<std::mutex> guard(impl_->mutex);
        const uint64_t sequence = GetU64(impl_->map, 40);
        PutU64(impl_->map, 40, sequence + 1);
    }

    if (media == Media::DEVICE && impl_->wheel != nullptr) {
        Status s = impl_->wheel->ArenaAlloc(out->gva.Value(), size_2m_aligned);
        if (s.IsError()) {
            return s;
        }
    }
    return Status::Ok();
}

Status MfPoolBackend::GvaToLocalPtr(Gva gva, LocalView* out)
{
    if (!impl_->joined) {
        return Status::Error(Code::Einval, "not joined");
    }
    if (out == nullptr) {
        return Status::Error(Code::Einval, "invalid args");
    }
    Impl::Endpoint ep;
    Status s = impl_->Decode(gva, &ep);
    if (s.IsError()) {
        return s;
    }
    if (ep.rank != impl_->rank) {
        return Status::Error(Code::Einval, "gva not in local slot");
    }
    if (ep.device) {
        if (impl_->wheel == nullptr) {
            return Status::Error(Code::Enodev, "device wheel missing");
        }
        return impl_->wheel->ArenaPtr(gva, &out->ptr);
    }
    const uint64_t file_offset = impl_->FileOffset(ep);
    if (file_offset > impl_->map_size) {
        return Status::Error(Code::Einval, "range exceeds mapping");
    }
    out->ptr = static_cast<char*>(impl_->map) + file_offset;
    out->rank = ep.rank;
    return Status::Ok();
}

Status MfPoolBackend::Copy(Gva src, Gva dst, uint64_t size, uint32_t flags)
{
    (void)flags;
    if (!impl_->joined) {
        return Status::Error(Code::Einval, "not joined");
    }
    if (size == 0) {
        return Status::Ok();
    }
    Impl::Endpoint src_ep;
    Impl::Endpoint dst_ep;
    Status s = impl_->Decode(src, &src_ep);
    if (s.IsError()) {
        return s;
    }
    s = impl_->Decode(dst, &dst_ep);
    if (s.IsError()) {
        return s;
    }
    if (src_ep.offset + size > impl_->SlotSize(src_ep) ||
        dst_ep.offset + size > impl_->SlotSize(dst_ep)) {
        return Status::Error(Code::Einval, "copy range exceeds slot");
    }
    std::memcpy(static_cast<char*>(impl_->map) + impl_->FileOffset(dst_ep),
                static_cast<char*>(impl_->map) + impl_->FileOffset(src_ep),
                static_cast<size_t>(size));
    return Status::Ok();
}

Status MfPoolBackend::BatchCopy(const HostBatchDesc& batch)
{
    for (uint32_t i = 0; i < batch.count; ++i) {
        Status s = Copy(Gva::From(batch.src[i]), Gva::From(batch.dst[i]), batch.sizes[i], 0);
        if (s.IsError()) {
            return Status::Error(s.code(), "batch segment " + std::to_string(i) + ": " +
                                                s.message());
        }
    }
    return Status::Ok();
}

Status MfPoolBackend::DeviceBatchCopy(const DeviceBatchDesc& batch, void* stream)
{
    (void)stream;
    if (!impl_->joined) {
        return Status::Error(Code::Einval, "not joined");
    }
    if (batch.batch_size == 0) {
        return Status::Ok();
    }
    if (batch.sources == nullptr || batch.destinations == nullptr || batch.data_sizes == nullptr) {
        return Status::Error(Code::Einval, "null segment arrays");
    }

    std::lock_guard<std::mutex> guard(impl_->mutex);

    if (impl_->inflight + kEngineRoundSize > kEngineOutstandingLimit) {
        return Status::Error(Code::Eagain, "outstanding limit exceeded");
    }

    const uint64_t hash = FnvMix(0xcbf29ce484222325ull, batch.sources, batch.batch_size);
    const uint64_t hash2 = FnvMix(hash, batch.destinations, batch.batch_size);
    const uint64_t hash3 = FnvMix(hash2, batch.data_sizes, batch.batch_size);
    const uint64_t hash_t = ((hash3 ^ batch.src_type) * 0x100000001B3ull ^ batch.dst_type) *
                            0x100000001B3ull;

    std::vector<RoundSegment> plan;
    auto it = impl_->fingerprints.find(hash_t);
    const uint64_t pool_sequence = GetU64(impl_->map, 40);
    if (it != impl_->fingerprints.end() && it->second.pool_sequence == pool_sequence) {
        plan = it->second.plan;
        impl_->counters.fingerprint_hits += 1;
    } else {
        impl_->counters.validations += 1;
        plan.resize(batch.batch_size);
        for (uint32_t i = 0; i < batch.batch_size; ++i) {
            if (batch.data_sizes[i] == 0) {
                return Status::Error(Code::Einval,
                                     "segment " + std::to_string(i) + ": zero size");
            }
            const uint64_t size = batch.data_sizes[i];
            plan[i].size = size;
            plan[i].seg_index = i;
            plan[i].src_gva = batch.sources[i];
            plan[i].dst_gva = batch.destinations[i];
            plan[i].src_type = batch.src_type;
            plan[i].dst_type = batch.dst_type;
            if (batch.sources[i] == 0) {
                plan[i].is_zero = true;
                Status s = impl_->ResolveSegPtr(batch.destinations[i], batch.dst_type, size,
                                                &plan[i].dst);
                if (s.IsError()) {
                    return Status::Error(s.code(), "segment " + std::to_string(i) + ": " +
                                                        s.message());
                }
                continue;
            }
            plan[i].is_zero = false;
            Status s = impl_->ResolveSegPtr(batch.sources[i], batch.src_type, size,
                                            &plan[i].src);
            if (s.IsError()) {
                return Status::Error(s.code(), "segment " + std::to_string(i) + ": " +
                                                    s.message());
            }
            s = impl_->ResolveSegPtr(batch.destinations[i], batch.dst_type, size, &plan[i].dst);
            if (s.IsError()) {
                return Status::Error(s.code(), "segment " + std::to_string(i) + ": " +
                                                    s.message());
            }
        }
        impl_->fingerprints.erase(hash_t);
        if (impl_->fingerprints.size() >= kFingerprintCacheLimit) {
            impl_->fingerprints.clear();
        }
        Impl::FpEntry entry;
        entry.plan = plan;
        entry.pool_sequence = pool_sequence;
        impl_->fingerprints.emplace(hash_t, std::move(entry));
    }

    impl_->counters.batches += 1;
    impl_->inflight += std::min<uint32_t>(batch.batch_size, kEngineRoundSize);

    BatchTicket ticket;
    ticket.batch_id = GetU64(impl_->StatusPage(), 0) + 1;
    PutU64(impl_->StatusPage(), 0, ticket.batch_id);
    ticket.submit_ns = NowNs();
    ticket.segs_total = batch.batch_size;
    ticket.rounds_total =
        (batch.batch_size + kEngineRoundSize - 1) / kEngineRoundSize;
    impl_->last_batch_id = ticket.batch_id;

    Status batch_status = Status::Ok();
    uint32_t rounds_done = 0;
    for (uint32_t r = 0; r < ticket.rounds_total; ++r) {
        const uint32_t first = r * kEngineRoundSize;
        const uint32_t count =
            std::min<uint32_t>(kEngineRoundSize, ticket.segs_total - first);
        uint32_t failed_index = 0;
        const Status rs = impl_->executor->ExecuteRound(plan.data() + first, count, &failed_index);
        impl_->counters.rounds_executed += 1;
        rounds_done += 1;
        if (rs.IsOk()) {
            ticket.segs_done += count;
            impl_->counters.segments_copied += count;
        } else {
            ticket.segs_done += count - 1;
            ticket.segs_failed = 1;
            ticket.error_code = static_cast<uint32_t>(rs.code());
            ticket.error_seg = first + failed_index;
            impl_->counters.segments_copied += count - 1;
            if (batch_status.IsOk()) {
                batch_status = Status::Error(rs.code(), rs.message());
            }
        }
        ticket.rounds_done = rounds_done;
        impl_->StoreTicket(impl_->next_ticket_slot % kEngineTicketSlots, ticket);
    }

    ticket.complete_ns = NowNs();
    impl_->StoreTicket(impl_->next_ticket_slot % kEngineTicketSlots, ticket);
    impl_->next_ticket_slot += 1;
    impl_->inflight -= std::min<uint32_t>(batch.batch_size, kEngineRoundSize);
    return batch_status;
}

Status MfPoolBackend::RegisterBuffer(void* ptr, uint64_t size, AddrType type)
{
    if (ptr == nullptr || size == 0) {
        return Status::Error(Code::Einval, "invalid buffer");
    }
    if (type != AddrType::kHost && type != AddrType::kDevice) {
        return Status::Error(Code::Einval, "invalid buffer type");
    }
    std::lock_guard<std::mutex> guard(impl_->mutex);
    if (!impl_->joined) {
        return Status::Error(Code::Einval, "not joined");
    }
    const uint64_t addr = reinterpret_cast<uint64_t>(ptr);
    if (impl_->user_buffers.count(addr) != 0) {
        return Status::Error(Code::Ebusy, "buffer already registered");
    }
    Impl::UserBuffer entry;
    entry.size = size;
    entry.type = type;
    impl_->user_buffers.emplace(addr, entry);
    return Status::Ok();
}

Status MfPoolBackend::UnregisterBuffer(void* ptr)
{
    if (ptr == nullptr) {
        return Status::Error(Code::Einval, "invalid buffer");
    }
    std::lock_guard<std::mutex> guard(impl_->mutex);
    if (impl_->user_buffers.erase(reinterpret_cast<uint64_t>(ptr)) == 0) {
        return Status::Error(Code::Enoent, "buffer not registered");
    }
    return Status::Ok();
}

Status MfPoolBackend::Wait()
{
    if (!impl_->joined) {
        return Status::Error(Code::Einval, "not joined");
    }
    std::lock_guard<std::mutex> guard(impl_->mutex);
    impl_->inflight = 0;
    for (uint32_t i = 0; i < kEngineTicketSlots; ++i) {
        const BatchTicket ticket = impl_->LoadTicket(i);
        if (ticket.batch_id != 0 && ticket.complete_ns == 0) {
            return Status::Error(Code::Ebusy, "ticket still in flight");
        }
    }
    return Status::Ok();
}

Status MfPoolBackend::Shutdown()
{
    if (!impl_->joined) {
        return Status::Error(Code::Einval, "not joined");
    }
    if (impl_->wheel != nullptr) {
        impl_->wheel->Shutdown();
        impl_->wheel.reset();
    }
    impl_->executor.reset();
    impl_->user_buffers.clear();
    if (impl_->map != nullptr) {
        ::munmap(impl_->map, impl_->map_size);
    }
    impl_->map = nullptr;
    impl_->map_size = 0;
    if (impl_->fd >= 0) {
        ::close(impl_->fd);
    }
    impl_->fd = -1;
    impl_->joined = false;
    return Status::Ok();
}

EngineCounters MfPoolBackend::counters() const
{
    std::lock_guard<std::mutex> guard(impl_->mutex);
    return impl_->counters;
}

Status MfPoolBackend::QueryTicket(uint64_t batch_id, BatchTicket* out) const
{
    if (out == nullptr) {
        return Status::Error(Code::Einval, "invalid args");
    }
    std::lock_guard<std::mutex> guard(impl_->mutex);
    for (uint32_t i = 0; i < kEngineTicketSlots; ++i) {
        const BatchTicket ticket = impl_->LoadTicket(i);
        if (ticket.batch_id == batch_id) {
            *out = ticket;
            return Status::Ok();
        }
    }
    return Status::Error(Code::Enoent, "ticket not found");
}

Status MfPoolBackend::QueryLastTicket(BatchTicket* out) const
{
    if (out == nullptr) {
        return Status::Error(Code::Einval, "invalid args");
    }
    std::lock_guard<std::mutex> guard(impl_->mutex);
    if (impl_->last_batch_id == 0) {
        return Status::Error(Code::Enoent, "no batch submitted");
    }
    for (uint32_t i = 0; i < kEngineTicketSlots; ++i) {
        const BatchTicket ticket = impl_->LoadTicket(i);
        if (ticket.batch_id == impl_->last_batch_id) {
            *out = ticket;
            return Status::Ok();
        }
    }
    return Status::Error(Code::Enoent, "ticket not found");
}

void MfPoolBackend::SetRoundExecutorForTest(std::shared_ptr<IRoundExecutor> executor)
{
    std::lock_guard<std::mutex> guard(impl_->mutex);
    impl_->executor = std::move(executor);
}

void MfPoolBackend::DebugAddInflight(uint64_t segments)
{
    std::lock_guard<std::mutex> guard(impl_->mutex);
    impl_->inflight += segments;
}

void MfPoolBackend::DebugClearInflight()
{
    std::lock_guard<std::mutex> guard(impl_->mutex);
    impl_->inflight = 0;
}

}  // namespace jsfs::pool
