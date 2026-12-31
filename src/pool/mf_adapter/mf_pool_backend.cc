#include "mf_pool_backend.h"

#include <cstdlib>

#include <chrono>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

#include "eid_conf.h"
#include "log.h"
#include "poold_client.h"

namespace jsfs::pool {

namespace {

constexpr uint64_t k2M = 2ull * 1024ull * 1024ull;
constexpr uint64_t kHostGvaBase = 0x280000000000ull;
constexpr uint64_t kDeviceGvaBase = 0x100000000000ull;
constexpr uint64_t kRangeLimit = 16ull * 1024ull * 1024ull;

uint64_t NowNs()
{
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(now).count());
}

struct UserBuffer {
    uint64_t size = 0;
    AddrType type = AddrType::kHost;
};

struct Endpoint {
    bool device = false;
    uint32_t rank = 0;
    uint64_t offset = 0;
};

}  // namespace

struct MfPoolBackend::Impl {
    bool joined = false;
    uint64_t fsid = 0;
    uint32_t world = 0;
    uint32_t rank = 0;
    uint64_t max_dram = 0;
    uint64_t max_hbm = 0;
    PooldClient* poold = nullptr;
    uint32_t device_id = 0xFFFFFFFFu;
    std::vector<uint8_t> self_eid;
    uint32_t far_device = 0;
    std::vector<uint8_t> far_desc;

    std::shared_ptr<IRoundExecutor> test_executor;
    EngineCounters counters{};
    uint64_t next_batch_id = 1;
    uint64_t inflight = 0;
    BatchTicket tickets[kEngineTicketSlots]{};
    uint64_t inflight_guard = 0;

    std::mutex user_mutex;
    std::map<uint64_t, UserBuffer> user_buffers;

    std::mutex mutex;

    bool Decode(uint64_t gva, Endpoint* out) const
    {
        if (gva >= kHostGvaBase) {
            const uint64_t rel = gva - kHostGvaBase;
            if (rel < static_cast<uint64_t>(world) * max_dram) {
                out->device = false;
                out->rank = static_cast<uint32_t>(rel / max_dram);
                out->offset = rel % max_dram;
                return true;
            }
            return false;
        }
        if (gva >= kDeviceGvaBase && max_hbm != 0) {
            const uint64_t rel = gva - kDeviceGvaBase;
            if (rel < static_cast<uint64_t>(world) * max_hbm) {
                out->device = true;
                out->rank = static_cast<uint32_t>(rel / max_hbm);
                out->offset = rel % max_hbm;
                return true;
            }
        }
        return false;
    }

    bool RangeOk(const Endpoint& ep, uint64_t size) const
    {
        const uint64_t slot = ep.device ? max_hbm : max_dram;
        return size != 0 && size <= kRangeLimit && ep.offset + size <= slot;
    }

    Status ResolveSegPtr(uint64_t addr, uint32_t type, uint64_t size, void** out)
    {
        if (type == static_cast<uint32_t>(AddrType::kHost) ||
            type == static_cast<uint32_t>(AddrType::kDevice)) {
            std::lock_guard<std::mutex> guard(user_mutex);
            auto it = user_buffers.find(addr);
            if (it == user_buffers.end() || it->second.size < size) {
                return Status::Error(Code::Einval, "segment address not registered");
            }
            *out = reinterpret_cast<void*>(addr);
            return Status::Ok();
        }
        return Status::Error(Code::Einval, "unknown segment address type");
    }

    Status ExecuteRoundPoold(const RoundSegment* segments, uint32_t count, uint32_t* failed_index)
    {
        std::vector<uint8_t> staging;
        for (uint32_t i = 0; i < count; ++i) {
            const RoundSegment& seg = segments[i];
            Status s = Status::Ok();
            if (seg.is_zero) {
                staging.assign(static_cast<size_t>(seg.size), 0);
                s = poold->WriteRange(Gva::From(seg.dst_gva), staging.data(), seg.size);
            } else if (seg.src_type != static_cast<uint32_t>(AddrType::kGva) &&
                       seg.dst_type != static_cast<uint32_t>(AddrType::kGva)) {
                std::memcpy(seg.dst, seg.src, static_cast<size_t>(seg.size));
            } else if (seg.src_type != static_cast<uint32_t>(AddrType::kGva)) {
                s = poold->WriteRange(Gva::From(seg.dst_gva), seg.src, seg.size);
            } else if (seg.dst_type != static_cast<uint32_t>(AddrType::kGva)) {
                s = poold->ReadRange(Gva::From(seg.src_gva), seg.dst, seg.size);
            } else {
                staging.resize(static_cast<size_t>(seg.size));
                s = poold->ReadRange(Gva::From(seg.src_gva), staging.data(), seg.size);
                if (s.IsOk()) {
                    s = poold->WriteRange(Gva::From(seg.dst_gva), staging.data(), seg.size);
                }
            }
            if (s.IsError()) {
                *failed_index = i;
                return s;
            }
        }
        return Status::Ok();
    }
};

MfPoolBackend::MfPoolBackend() : impl_(new Impl()) {}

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
    const char* device_id = std::getenv("JSFS_DEVICE_ID");
    if (device_id == nullptr || device_id[0] == '\0') {
        JSFS_LOG_ERROR("mf", "join failed: JSFS_DEVICE_ID required");
        return Status::Error(Code::Einval, "JSFS_DEVICE_ID required");
    }
    const char* fatbin = std::getenv("JSFS_MF_FATBIN");
    if (fatbin == nullptr || fatbin[0] == '\0') {
        JSFS_LOG_ERROR("mf", "join failed: JSFS_MF_FATBIN required");
        return Status::Error(Code::Einval, "JSFS_MF_FATBIN required");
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
        return Status::Error(Code::Enodev, "poold required for mf backend");
    }
    if (config.world_size != config.poold->world() ||
        config.rank_id != config.poold->rank() ||
        config.max_dram_size != config.poold->max_dram() ||
        config.max_hbm_size != config.poold->max_hbm()) {
        return Status::Error(Code::Einval, "pool parameters mismatch poold session");
    }

    impl_->device_id = static_cast<uint32_t>(std::strtoul(device_id, nullptr, 0));
    const std::string rootinfo = DefaultRootInfoPath();
    std::vector<uint8_t> eid;
    Status s = FindEidByDevice(rootinfo, impl_->device_id, &eid);
    if (s.IsError()) {
        JSFS_LOG_ERROR("mf", "join failed: find eid: %s", s.message().c_str());
        return s;
    }
    impl_->self_eid = eid;

    uint32_t far_device = 0;
    std::vector<uint8_t> desc;
    s = config.poold->Link(impl_->device_id, eid, &far_device, &desc);
    if (s.IsError()) {
        JSFS_LOG_ERROR("mf", "join failed: pool link: %s", s.message().c_str());
        return s;
    }

    impl_->fsid = config.fsid;
    impl_->world = config.world_size;
    impl_->rank = config.rank_id;
    impl_->max_dram = config.max_dram_size;
    impl_->max_hbm = config.max_hbm_size;
    impl_->poold = config.poold;
    impl_->far_device = far_device;
    impl_->far_desc = std::move(desc);
    impl_->joined = true;
    return Status::Ok();
}

Status MfPoolBackend::Allocate(uint64_t size, Media media, GvaInfo* out)
{
    if (!impl_->joined) {
        return Status::Error(Code::Einval, "not joined");
    }
    if (out == nullptr || size == 0 || size % k2M != 0) {
        return Status::Error(Code::Einval, "size must be non-zero 2M aligned");
    }
    if (impl_->poold == nullptr) {
        return Status::Error(Code::Enodev, "poold required for allocation");
    }
    return impl_->poold->Alloc(media, size, out);
}

Status MfPoolBackend::ReadRange(Gva gva, void* local, uint64_t size)
{
    if (!impl_->joined) {
        return Status::Error(Code::Einval, "not joined");
    }
    if (local == nullptr) {
        return Status::Error(Code::Einval, "local buffer is null");
    }
    Endpoint ep;
    if (!impl_->Decode(gva.Value(), &ep) || !impl_->RangeOk(ep, size)) {
        return Status::Error(Code::Einval, "invalid read range");
    }
    return impl_->poold->ReadRange(gva, local, size);
}

Status MfPoolBackend::WriteRange(Gva gva, const void* local, uint64_t size)
{
    if (!impl_->joined) {
        return Status::Error(Code::Einval, "not joined");
    }
    if (local == nullptr) {
        return Status::Error(Code::Einval, "local buffer is null");
    }
    Endpoint ep;
    if (!impl_->Decode(gva.Value(), &ep) || !impl_->RangeOk(ep, size)) {
        return Status::Error(Code::Einval, "invalid write range");
    }
    return impl_->poold->WriteRange(gva, local, size);
}

Status MfPoolBackend::DeviceBatchCopy(const DeviceBatchDesc& batch, void* stream)
{
    (void)stream;
    if (!impl_->joined) {
        return Status::Error(Code::Einval, "not joined");
    }
    if (batch.batch_size == 0 || batch.sources == nullptr || batch.destinations == nullptr ||
        batch.data_sizes == nullptr) {
        return Status::Error(Code::Einval, "invalid device batch desc");
    }

    std::lock_guard<std::mutex> guard(impl_->mutex);
    if (impl_->inflight != 0 &&
        impl_->inflight + batch.batch_size > kEngineOutstandingLimit) {
        return Status::Error(Code::Eagain, "outstanding limit exceeded");
    }
    impl_->counters.validations += 1;

    std::vector<RoundSegment> segments;
    segments.reserve(batch.batch_size);
    for (uint32_t i = 0; i < batch.batch_size; ++i) {
        RoundSegment seg;
        seg.seg_index = i;
        seg.size = batch.data_sizes[i];
        seg.src_type = batch.src_type;
        seg.dst_type = batch.dst_type;
        if (seg.size > kRangeLimit) {
            return Status::Error(Code::Einval, "segment too large");
        }
        if (batch.src_type != static_cast<uint32_t>(AddrType::kGva)) {
            Status s = impl_->ResolveSegPtr(batch.sources[i], batch.src_type, seg.size, &seg.src);
            if (s.IsError()) {
                return s;
            }
            seg.src_gva = batch.sources[i];
        } else {
            Endpoint ep;
            if (!impl_->Decode(batch.sources[i], &ep) || !impl_->RangeOk(ep, seg.size)) {
                return Status::Error(Code::Einval, "invalid segment source gva");
            }
            seg.src_gva = batch.sources[i];
        }
        if (batch.dst_type != static_cast<uint32_t>(AddrType::kGva)) {
            Status s = impl_->ResolveSegPtr(batch.destinations[i], batch.dst_type, seg.size, &seg.dst);
            if (s.IsError()) {
                return s;
            }
            seg.dst_gva = batch.destinations[i];
        } else {
            Endpoint ep;
            if (!impl_->Decode(batch.destinations[i], &ep) || !impl_->RangeOk(ep, seg.size)) {
                return Status::Error(Code::Einval, "invalid segment destination gva");
            }
            seg.dst_gva = batch.destinations[i];
        }
        segments.push_back(seg);
    }

    const uint32_t rounds =
        (batch.batch_size + kEngineRoundSize - 1) / kEngineRoundSize;
    impl_->inflight += batch.batch_size;
    BatchTicket ticket;
    ticket.batch_id = impl_->next_batch_id++;
    ticket.submit_ns = NowNs();
    ticket.segs_total = batch.batch_size;
    ticket.rounds_total = rounds;

    uint32_t done = 0;
    for (uint32_t r = 0; r < rounds; ++r) {
        const uint32_t begin = r * kEngineRoundSize;
        const uint32_t count = std::min(kEngineRoundSize, batch.batch_size - begin);
        uint32_t failed_index = kEngineInvalidSeg;
        Status s;
        if (impl_->test_executor != nullptr) {
            s = impl_->test_executor->ExecuteRound(segments.data() + begin, count, &failed_index);
        } else {
            s = impl_->ExecuteRoundPoold(segments.data() + begin, count, &failed_index);
        }
        impl_->counters.rounds_executed += 1;
        if (s.IsError()) {
            const uint32_t segs_done_in_round =
                failed_index == kEngineInvalidSeg ? 0 : failed_index;
            ticket.segs_done = done + segs_done_in_round;
            ticket.segs_failed = ticket.segs_total - ticket.segs_done;
            ticket.error_code = static_cast<uint32_t>(s.code());
            ticket.error_seg = failed_index == kEngineInvalidSeg
                                   ? kEngineInvalidSeg
                                   : begin + failed_index;
            ticket.rounds_done = r + 1;
            ticket.complete_ns = NowNs();
            impl_->inflight -= batch.batch_size;
            impl_->tickets[ticket.batch_id % kEngineTicketSlots] = ticket;
            return s;
        }
        done += count;
    }

    ticket.segs_done = done;
    ticket.rounds_done = rounds;
    ticket.complete_ns = NowNs();
    impl_->inflight -= batch.batch_size;
    impl_->tickets[ticket.batch_id % kEngineTicketSlots] = ticket;
    impl_->counters.batches += 1;
    impl_->counters.segments_copied += batch.batch_size;
    return Status::Ok();
}

Status MfPoolBackend::RegisterBuffer(void* ptr, uint64_t size, AddrType type)
{
    if (ptr == nullptr || size == 0) {
        return Status::Error(Code::Einval, "invalid buffer");
    }
    if (type == AddrType::kGva) {
        return Status::Error(Code::Einval, "gva buffer registration is not allowed");
    }
    std::lock_guard<std::mutex> guard(impl_->user_mutex);
    const uint64_t addr = reinterpret_cast<uint64_t>(ptr);
    if (impl_->user_buffers.count(addr) != 0) {
        return Status::Error(Code::Ebusy, "buffer already registered");
    }
    impl_->user_buffers[addr] = UserBuffer{size, type};
    return Status::Ok();
}

Status MfPoolBackend::UnregisterBuffer(void* ptr)
{
    if (ptr == nullptr) {
        return Status::Error(Code::Einval, "invalid buffer");
    }
    std::lock_guard<std::mutex> guard(impl_->user_mutex);
    const uint64_t addr = reinterpret_cast<uint64_t>(ptr);
    if (impl_->user_buffers.erase(addr) == 0) {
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
    return Status::Ok();
}

Status MfPoolBackend::Shutdown()
{
    std::lock_guard<std::mutex> guard(impl_->mutex);
    impl_->joined = false;
    impl_->world = 0;
    impl_->rank = 0;
    impl_->fsid = 0;
    impl_->max_dram = 0;
    impl_->max_hbm = 0;
    impl_->poold = nullptr;
    impl_->test_executor.reset();
    std::lock_guard<std::mutex> uguard(impl_->user_mutex);
    impl_->user_buffers.clear();
    return Status::Ok();
}

EngineCounters MfPoolBackend::counters() const
{
    return impl_->counters;
}

Status MfPoolBackend::QueryTicket(uint64_t batch_id, BatchTicket* out) const
{
    if (out == nullptr) {
        return Status::Error(Code::Einval, "invalid args");
    }
    std::lock_guard<std::mutex> guard(impl_->mutex);
    if (batch_id >= impl_->next_batch_id) {
        return Status::Error(Code::Enoent, "ticket not found");
    }
    *out = impl_->tickets[batch_id % kEngineTicketSlots];
    if (out->batch_id != batch_id) {
        return Status::Error(Code::Enoent, "ticket not found");
    }
    return Status::Ok();
}

Status MfPoolBackend::QueryLastTicket(BatchTicket* out) const
{
    if (out == nullptr) {
        return Status::Error(Code::Einval, "invalid args");
    }
    std::lock_guard<std::mutex> guard(impl_->mutex);
    if (impl_->next_batch_id <= 1) {
        return Status::Error(Code::Enoent, "no batch submitted");
    }
    *out = impl_->tickets[(impl_->next_batch_id - 1) % kEngineTicketSlots];
    return Status::Ok();
}

void MfPoolBackend::SetRoundExecutorForTest(std::shared_ptr<IRoundExecutor> executor)
{
    std::lock_guard<std::mutex> guard(impl_->mutex);
    impl_->test_executor = std::move(executor);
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
