#include "extent_tree.h"

#include <algorithm>
#include <cstring>

namespace jsfs::meta {

namespace {

void Bump(MetaBuf* buf)
{
    MetaBlockView view(buf->data);
    view.set_sequence(view.sequence() + 1);
    view.set_version_field(view.version_field() + 1);
    view.RecomputeCrc();
}

uint64_t ClampValidLen(uint64_t file_size, uint64_t ext_start, const ExtentRecordView& record)
{
    const uint64_t ext_len =
        std::min<uint64_t>(record.physical_length(), record.chunk_count() * kChunkSize);
    if (file_size <= ext_start) {
        return 0;
    }
    return std::min(file_size - ext_start, ext_len);
}

}  // namespace

ExtentTree::ExtentTree(MetaStore* store, MetaAllocator* allocator)
    : store_(store), allocator_(allocator) {}

Status ExtentTree::ReadFileBlock(Gva file, MetaBuf* buf)
{
    Status s = store_->ReadBlock(file, buf->data);
    if (s.IsError()) {
        return s;
    }
    const MetaBlockView view(buf->data);
    if (view.record_type() != kRecordFile) {
        return Status::Error(Code::Einval, "not a file");
    }
    if (!view.HeaderCrcOk()) {
        return Status::Error(Code::Eio, "metablock crc mismatch");
    }
    return Status::Ok();
}

Status ExtentTree::BumpVersion(Gva file, MetaBuf* buf)
{
    Bump(buf);
    return store_->WriteBlock(file, buf->data);
}

Status ExtentTree::AppendExtentPage(Gva file, MetaBuf* buf, Gva* new_page)
{
    Gva page_gva;
    Status s = allocator_->AllocBlock(16384, &page_gva);
    if (s.IsError()) {
        return s;
    }
    MetaBlockView view(buf->data);
    Gva tail = view.payload_gva();
    if (tail.IsZero()) {
        view.set_payload_gva(page_gva);
        view.RecomputeCrc();
        s = store_->WriteBlock(file, buf->data);
        if (s.IsError()) {
            return s;
        }
    } else {
        PageBuf last;
        s = store_->ReadPage(tail, last.data);
        if (s.IsError()) {
            return s;
        }
        PageView last_view(last.data);
        while (!last_view.next_gva().IsZero()) {
            tail = last_view.next_gva();
            s = store_->ReadPage(tail, last.data);
            if (s.IsError()) {
                return s;
            }
            last_view = PageView(last.data);
        }
        last_view.set_next_gva(page_gva);
        last_view.RecomputeCrc();
        s = store_->WritePage(tail, last.data);
        if (s.IsError()) {
            return s;
        }
    }
    PageBuf page;
    std::memset(page.data, 0, sizeof(page.data));
    PageView pv(page.data);
    pv.set_page_gva(page_gva);
    pv.set_owner_gva(file);
    pv.set_generation(1);
    pv.set_version(view.version_field() + 1);
    pv.set_count(0);
    pv.ZeroSlots();
    pv.RecomputeCrc();
    s = store_->WritePage(page_gva, page.data);
    if (s.IsError()) {
        return s;
    }
    *new_page = page_gva;
    return Status::Ok();
}

Status ExtentTree::AddExtent(Gva file, const ExtentModel& extent)
{
    MetaBuf buf;
    Status s = ReadFileBlock(file, &buf);
    if (s.IsError()) {
        return s;
    }
    MetaBlockView view(buf.data);
    if (view.inline_count() < kInlineExtents) {
        ExtentRecordView record(buf.data + kOfsInlinePayload +
                                view.inline_count() * kExtentRecordSize);
        record.Store(extent);
        view.set_inline_count(view.inline_count() + 1);
        return BumpVersion(file, &buf);
    }
    Gva page_gva = view.payload_gva();
    while (!page_gva.IsZero()) {
        PageBuf page;
        s = store_->ReadPage(page_gva, page.data);
        if (s.IsError()) {
            return s;
        }
        PageView pv(page.data);
        if (pv.count() < kExtentSlotsPerPage) {
            ExtentRecordView record(pv.slot(pv.count(), kExtentRecordSize));
            record.Store(extent);
            pv.set_count(pv.count() + 1);
            pv.RecomputeCrc();
            s = store_->WritePage(page_gva, page.data);
            if (s.IsError()) {
                return s;
            }
            return BumpVersion(file, &buf);
        }
        page_gva = pv.next_gva();
    }
    Gva new_page;
    s = AppendExtentPage(file, &buf, &new_page);
    if (s.IsError()) {
        return s;
    }
    PageBuf page;
    s = store_->ReadPage(new_page, page.data);
    if (s.IsError()) {
        return s;
    }
    PageView pv(page.data);
    ExtentRecordView record(pv.slot(0, kExtentRecordSize));
    record.Store(extent);
    pv.set_count(1);
    pv.RecomputeCrc();
    s = store_->WritePage(new_page, page.data);
    if (s.IsError()) {
        return s;
    }
    return BumpVersion(file, &buf);
}

Status ExtentTree::LoadPlan(Gva file, std::vector<ExtentModel>* out)
{
    if (out == nullptr) {
        return Status::Error(Code::Einval, "out is null");
    }
    MetaBuf buf;
    Status s = ReadFileBlock(file, &buf);
    if (s.IsError()) {
        return s;
    }
    const MetaBlockView view(buf.data);
    out->clear();
    for (uint32_t i = 0; i < view.inline_count(); ++i) {
        const ExtentRecordView record(buf.data + kOfsInlinePayload + i * kExtentRecordSize);
        ExtentModel model;
        record.Load(&model);
        if (model.state != kExtentFree) {
            out->push_back(model);
        }
    }
    Gva page_gva = view.payload_gva();
    while (!page_gva.IsZero()) {
        PageBuf page;
        s = store_->ReadPage(page_gva, page.data);
        if (s.IsError()) {
            return s;
        }
        const PageView pv(page.data);
        if (!pv.CrcOk()) {
            return Status::Error(Code::Eio, "extent page crc mismatch");
        }
        for (uint32_t i = 0; i < pv.count(); ++i) {
            const ExtentRecordView record(pv.slot(i, kExtentRecordSize));
            ExtentModel model;
            record.Load(&model);
            if (model.state != kExtentFree) {
                out->push_back(model);
            }
        }
        page_gva = pv.next_gva();
    }
    std::sort(out->begin(), out->end(),
              [](const ExtentModel& a, const ExtentModel& b) { return a.logical_start < b.logical_start; });
    return Status::Ok();
}

Status ExtentTree::CommitValid(Gva file, uint64_t size, uint64_t mtime)
{
    MetaBuf buf;
    Status s = ReadFileBlock(file, &buf);
    if (s.IsError()) {
        return s;
    }
    MetaBlockView view(buf.data);
    uint8_t* base = buf.data + kOfsInlinePayload;
    for (uint32_t i = 0; i < view.inline_count(); ++i) {
        ExtentRecordView record(base + i * kExtentRecordSize);
        if (record.state() == kExtentFree || record.state() == kExtentDeleting) {
            continue;
        }
        if (record.state() == kExtentAllocated) {
            record.set_state(kExtentCommitted);
        }
        record.set_valid_kind(kValidRange);
        record.set_valid_off(0);
        const uint64_t ext_start = record.logical_start() * kChunkSize;
        record.set_valid_len(ClampValidLen(size, ext_start, record));
    }
    view.RecomputePayloadCrc();
    Gva page_gva = view.payload_gva();
    while (!page_gva.IsZero()) {
        PageBuf page;
        s = store_->ReadPage(page_gva, page.data);
        if (s.IsError()) {
            return s;
        }
        PageView pv(page.data);
        bool dirty = false;
        for (uint32_t i = 0; i < pv.count(); ++i) {
            ExtentRecordView record(pv.slot(i, kExtentRecordSize));
            if (record.state() == kExtentFree || record.state() == kExtentDeleting) {
                continue;
            }
            if (record.state() == kExtentAllocated) {
                record.set_state(kExtentCommitted);
                dirty = true;
            }
            record.set_valid_kind(kValidRange);
            record.set_valid_off(0);
            const uint64_t ext_start = record.logical_start() * kChunkSize;
            const uint64_t valid = ClampValidLen(size, ext_start, record);
            if (record.valid_len() != valid) {
                dirty = true;
            }
            record.set_valid_len(valid);
        }
        if (dirty) {
            pv.RecomputeCrc();
            s = store_->WritePage(page_gva, page.data);
            if (s.IsError()) {
                return s;
            }
        }
        page_gva = pv.next_gva();
    }
    view.set_size(size);
    view.set_mtime(mtime);
    view.set_ctime(mtime);
    return BumpVersion(file, &buf);
}

Status ExtentTree::Truncate(Gva file, uint64_t new_size, uint64_t mtime,
                            std::vector<std::pair<Gva, uint64_t>>* freed_extents)
{
    MetaBuf buf;
    Status s = ReadFileBlock(file, &buf);
    if (s.IsError()) {
        return s;
    }
    MetaBlockView view(buf.data);
    const uint64_t boundary = (new_size + kChunkSize - 1) / kChunkSize;
    uint8_t* base = buf.data + kOfsInlinePayload;
    for (uint32_t i = 0; i < view.inline_count(); ++i) {
        ExtentRecordView record(base + i * kExtentRecordSize);
        if (record.state() == kExtentFree) {
            continue;
        }
        if (record.logical_start() >= boundary) {
            if (freed_extents != nullptr) {
                freed_extents->push_back({record.data_gva(), record.physical_length()});
            }
            record.set_state(kExtentDeleting);
        } else if (record.logical_start() + record.chunk_count() > boundary) {
            const uint32_t keep = static_cast<uint32_t>(boundary - record.logical_start());
            record.set_chunk_count(keep);
            record.set_physical_length(keep * kChunkSize);
        }
        if (record.state() == kExtentCommitted) {
            const uint64_t ext_start = record.logical_start() * kChunkSize;
            record.set_valid_kind(kValidRange);
            record.set_valid_off(0);
            record.set_valid_len(ClampValidLen(new_size, ext_start, record));
        }
    }
    view.RecomputePayloadCrc();
    Gva page_gva = view.payload_gva();
    while (!page_gva.IsZero()) {
        PageBuf page;
        s = store_->ReadPage(page_gva, page.data);
        if (s.IsError()) {
            return s;
        }
        PageView pv(page.data);
        bool dirty = false;
        for (uint32_t i = 0; i < pv.count(); ++i) {
            ExtentRecordView record(pv.slot(i, kExtentRecordSize));
            if (record.state() == kExtentFree) {
                continue;
            }
            if (record.logical_start() >= boundary) {
                if (freed_extents != nullptr) {
                    freed_extents->push_back({record.data_gva(), record.physical_length()});
                }
                record.set_state(kExtentDeleting);
                dirty = true;
            } else if (record.logical_start() + record.chunk_count() > boundary) {
                const uint32_t keep = static_cast<uint32_t>(boundary - record.logical_start());
                record.set_chunk_count(keep);
                record.set_physical_length(keep * kChunkSize);
                dirty = true;
            }
            if (record.state() == kExtentCommitted) {
                const uint64_t ext_start = record.logical_start() * kChunkSize;
                const uint64_t valid = ClampValidLen(new_size, ext_start, record);
                record.set_valid_kind(kValidRange);
                record.set_valid_off(0);
                if (record.valid_len() != valid) {
                    record.set_valid_len(valid);
                    dirty = true;
                }
            }
        }
        if (dirty) {
            pv.RecomputeCrc();
            s = store_->WritePage(page_gva, page.data);
            if (s.IsError()) {
                return s;
            }
        }
        page_gva = pv.next_gva();
    }
    view.set_size(new_size);
    view.set_mtime(mtime);
    view.set_ctime(mtime);
    return BumpVersion(file, &buf);
}

}  // namespace jsfs::meta
