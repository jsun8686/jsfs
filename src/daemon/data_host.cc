#include "data_host.h"

#include <algorithm>
#include <chrono>
#include <cstring>

#include "layout.h"

namespace jsfs::daemon {

namespace {

uint64_t NowNs()
{
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(now).count());
}

uint64_t Clamp(uint64_t v, uint64_t lo, uint64_t hi)
{
    return std::min(std::max(v, lo), hi);
}

}  // namespace

DataHost::DataHost(meta::MetaStore* store, meta::MetaAllocator* allocator,
                   meta::ExtentTree* extents, pool::IPoolBackend* backend)
    : store_(store),
      allocator_(allocator),
      extents_(extents),
      backend_(backend),
      bounce_gva_(),
      bounce_ptr_(nullptr) {}

Status DataHost::Init()
{
    Status s = allocator_->AllocBlock(2ull * 1024 * 1024, &bounce_gva_);
    if (s.IsError()) {
        return s;
    }
    pool::LocalView view;
    s = backend_->GvaToLocalPtr(bounce_gva_, &view);
    if (s.IsError()) {
        return s;
    }
    bounce_ptr_ = view.ptr;
    return Status::Ok();
}

Status DataHost::ReadRange(Gva from, uint64_t offset, void* out, uint64_t len)
{
    pool::LocalView local;
    if (backend_->GvaToLocalPtr(from + offset, &local).IsOk()) {
        std::memcpy(out, local.ptr, len);
        return Status::Ok();
    }
    Status s = backend_->Copy(from + offset, bounce_gva_, len, 0);
    if (s.IsError()) {
        return s;
    }
    std::memcpy(out, bounce_ptr_, len);
    return Status::Ok();
}

Status DataHost::WriteRange(Gva to, uint64_t offset, const void* in, uint64_t len)
{
    pool::LocalView local;
    if (backend_->GvaToLocalPtr(to + offset, &local).IsOk()) {
        std::memcpy(local.ptr, in, len);
        return Status::Ok();
    }
    std::memcpy(bounce_ptr_, in, len);
    return backend_->Copy(bounce_gva_, to + offset, len, 0);
}

Status DataHost::LoadPlanCached(Gva file, std::vector<meta::ExtentModel>* out)
{
    meta::BlockHead head;
    bool crc_ok = true;
    Status s = store_->ProbeHead(file, &head, &crc_ok);
    if (s.IsError()) {
        return s;
    }
    if (!crc_ok) {
        return Status::Error(Code::Eio, "metablock crc mismatch");
    }
    std::lock_guard<std::mutex> guard(mutex_);
    auto it = plans_.find(file.Value());
    if (it != plans_.end() && it->second.version_field == head.version_field) {
        *out = it->second.plan;
        return Status::Ok();
    }
    std::vector<meta::ExtentModel> plan;
    s = extents_->LoadPlan(file, &plan);
    if (s.IsError()) {
        return s;
    }
    PlanEntry entry;
    entry.plan = plan;
    entry.version_field = head.version_field;
    plans_[file.Value()] = entry;
    *out = plan;
    return Status::Ok();
}

Status DataHost::ZeroHole(Gva file, uint64_t from, uint64_t to)
{
    if (from >= to) {
        return Status::Ok();
    }
    std::vector<meta::ExtentModel> plan;
    Status s = extents_->LoadPlan(file, &plan);
    if (s.IsError()) {
        return s;
    }
    std::vector<uint8_t> zeros(2ull * 1024 * 1024, 0);
    for (const meta::ExtentModel& extent : plan) {
        if (extent.state == meta::kExtentDeleting || extent.state == meta::kExtentFree) {
            continue;
        }
        const uint64_t ext_start = extent.logical_start * meta::kChunkSize;
        const uint64_t ext_len = std::min<uint64_t>(extent.physical_length,
                                                    extent.chunk_count * meta::kChunkSize);
        const uint64_t seg_start = Clamp(from, ext_start, ext_start + ext_len);
        const uint64_t seg_end = Clamp(to, ext_start, ext_start + ext_len);
        if (seg_start >= seg_end) {
            continue;
        }
        uint64_t done = 0;
        const uint64_t len = seg_end - seg_start;
        while (done < len) {
            const uint64_t step = std::min<uint64_t>(len - done, 2ull * 1024 * 1024);
            s = WriteRange(extent.data_gva, seg_start - ext_start + done, zeros.data(), step);
            if (s.IsError()) {
                return s;
            }
            done += step;
        }
    }
    return Status::Ok();
}

Status DataHost::Read(Gva file, uint64_t offset, uint64_t size, std::vector<uint8_t>* out)
{
    out->clear();
    if (size == 0) {
        return Status::Ok();
    }
    meta::MetaBuf buf;
    Status s = store_->ReadBlock(file, buf.data);
    if (s.IsError()) {
        return s;
    }
    const meta::MetaBlockView view(buf.data);
    if (!view.HeaderCrcOk()) {
        return Status::Error(Code::Eio, "metablock crc mismatch");
    }
    if (view.record_type() != meta::kRecordFile) {
        return Status::Error(Code::Einval, "not a file");
    }
    if (offset >= view.size()) {
        return Status::Ok();
    }
    const uint64_t end = std::min(offset + size, view.size());
    out->assign(end - offset, 0);

    std::vector<meta::ExtentModel> plan;
    s = LoadPlanCached(file, &plan);
    if (s.IsError()) {
        return s;
    }
    for (const meta::ExtentModel& extent : plan) {
        if (extent.state == meta::kExtentDeleting || extent.state == meta::kExtentFree) {
            continue;
        }
        if (extent.valid_kind != meta::kValidRange) {
            continue;
        }
        const uint64_t ext_start = extent.logical_start * meta::kChunkSize;
        const uint64_t ext_len = std::min<uint64_t>(extent.physical_length,
                                                    extent.chunk_count * meta::kChunkSize);
        const uint64_t seg_start = Clamp(offset, ext_start, ext_start + ext_len);
        const uint64_t seg_end = Clamp(end, ext_start, ext_start + ext_len);
        if (seg_start >= seg_end) {
            continue;
        }
        const uint64_t copy_start = Clamp(seg_start, ext_start + extent.valid_off,
                                          ext_start + extent.valid_off + extent.valid_len);
        const uint64_t copy_end = Clamp(seg_end, ext_start + extent.valid_off,
                                        ext_start + extent.valid_off + extent.valid_len);
        if (copy_start >= copy_end) {
            continue;
        }
        const uint64_t len = copy_end - copy_start;
        const uint64_t into = copy_start - offset;
        uint64_t done = 0;
        while (done < len) {
            const uint64_t step = std::min<uint64_t>(len - done, 2ull * 1024 * 1024);
            s = ReadRange(extent.data_gva, copy_start - ext_start + done,
                          out->data() + into + done, step);
            if (s.IsError()) {
                return s;
            }
            done += step;
        }
    }
    return Status::Ok();
}

Status DataHost::Write(Gva file, uint64_t offset, const void* data, uint64_t size,
                       uint64_t* written)
{
    if (written == nullptr || (size > 0 && data == nullptr)) {
        return Status::Error(Code::Einval, "invalid args");
    }
    if (size == 0) {
        *written = 0;
        return Status::Ok();
    }
    meta::MetaBuf buf;
    Status s = store_->ReadBlock(file, buf.data);
    if (s.IsError()) {
        return s;
    }
    const meta::MetaBlockView view(buf.data);
    if (!view.HeaderCrcOk()) {
        return Status::Error(Code::Eio, "metablock crc mismatch");
    }
    if (view.record_type() != meta::kRecordFile) {
        return Status::Error(Code::Einval, "not a file");
    }

    const uint64_t old_size = view.size();
    const uint64_t new_end = std::max(offset + size, old_size);
    std::vector<meta::ExtentModel> plan;
    s = extents_->LoadPlan(file, &plan);
    if (s.IsError()) {
        return s;
    }

    const uint64_t need_chunks = (new_end + meta::kChunkSize - 1) / meta::kChunkSize;
    std::vector<meta::ExtentModel> sorted = plan;
    std::sort(sorted.begin(), sorted.end(),
              [](const meta::ExtentModel& a, const meta::ExtentModel& b) {
                  return a.logical_start < b.logical_start;
              });
    uint64_t covered_until = 0;
    std::vector<std::pair<uint64_t, uint64_t>> gaps;
    for (const meta::ExtentModel& extent : sorted) {
        if (extent.state == meta::kExtentDeleting || extent.state == meta::kExtentFree) {
            continue;
        }
        if (extent.logical_start > covered_until) {
            gaps.push_back({covered_until, extent.logical_start});
        }
        covered_until =
            std::max(covered_until, extent.logical_start + extent.chunk_count);
    }
    if (covered_until < need_chunks) {
        gaps.push_back({covered_until, need_chunks});
    }
    for (const auto& gap : gaps) {
        const uint64_t chunks = gap.second - gap.first;
        pool::GvaInfo data_block;
        s = allocator_->AllocData(chunks * meta::kChunkSize, &data_block);
        if (s.IsError()) {
            return s;
        }
        meta::ExtentModel model;
        model.logical_start = gap.first;
        model.chunk_count = static_cast<uint32_t>(chunks);
        model.state = meta::kExtentAllocated;
        model.data_gva = data_block.gva;
        model.owner_rank = data_block.owner_rank;
        model.valid_kind = meta::kValidRange;
        model.physical_length = chunks * meta::kChunkSize;
        model.block_generation = 1;
        model.valid_off = 0;
        model.valid_len = 0;
        s = extents_->AddExtent(file, model);
        if (s.IsError()) {
            return s;
        }
        sorted.push_back(model);
    }

    {
        std::lock_guard<std::mutex> guard(mutex_);
        plans_.erase(file.Value());
    }

    for (const meta::ExtentModel& extent : sorted) {
        if (extent.state == meta::kExtentDeleting || extent.state == meta::kExtentFree) {
            continue;
        }
        const uint64_t ext_start = extent.logical_start * meta::kChunkSize;
        const uint64_t ext_len = std::min<uint64_t>(extent.physical_length,
                                                    extent.chunk_count * meta::kChunkSize);
        const uint64_t seg_start = Clamp(offset, ext_start, ext_start + ext_len);
        const uint64_t seg_end = Clamp(offset + size, ext_start, ext_start + ext_len);
        if (seg_start >= seg_end) {
            continue;
        }
        const uint64_t len = seg_end - seg_start;
        uint64_t done = 0;
        while (done < len) {
            const uint64_t step = std::min<uint64_t>(len - done, 2ull * 1024 * 1024);
            s = WriteRange(extent.data_gva, seg_start - ext_start + done,
                           static_cast<const uint8_t*>(data) + (seg_start - offset) + done, step);
            if (s.IsError()) {
                return s;
            }
            done += step;
        }
    }

    if (offset > old_size) {
        s = ZeroHole(file, old_size, offset);
        if (s.IsError()) {
            return s;
        }
    }

    s = extents_->CommitValid(file, new_end, NowNs());
    if (s.IsError()) {
        return s;
    }
    *written = size;
    return Status::Ok();
}

Status DataHost::Truncate(Gva file, uint64_t new_size, uint64_t now_ms, uint64_t quarantine_ms)
{
    meta::MetaBuf buf;
    Status s = store_->ReadBlock(file, buf.data);
    if (s.IsError()) {
        return s;
    }
    const meta::MetaBlockView view(buf.data);
    if (!view.HeaderCrcOk()) {
        return Status::Error(Code::Eio, "metablock crc mismatch");
    }
    const uint64_t old_size = view.size();
    if (new_size > old_size) {
        s = ZeroHole(file, old_size, new_size);
        if (s.IsError()) {
            return s;
        }
    }
    std::vector<std::pair<Gva, uint64_t>> freed;
    s = extents_->Truncate(file, new_size, NowNs(), &freed);
    if (s.IsError()) {
        return s;
    }
    for (const auto& item : freed) {
        allocator_->Free(item.first, item.second, quarantine_ms, now_ms);
    }
    std::lock_guard<std::mutex> guard(mutex_);
    plans_.erase(file.Value());
    return Status::Ok();
}

}  // namespace jsfs::daemon
