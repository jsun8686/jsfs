#include "dir_tree.h"

#include <algorithm>
#include <cstring>

namespace jsfs::meta {

namespace {

Status ValidateName(std::string_view name)
{
    if (name.empty() || name.size() > kNameInlineMax) {
        return Status::Error(Code::Einval, "invalid name length");
    }
    if (name.find('/') != std::string_view::npos ||
        name.find('\0') != std::string_view::npos) {
        return Status::Error(Code::Einval, "invalid name character");
    }
    return Status::Ok();
}

uint64_t EncodeCookie(uint32_t version, uint32_t region, uint32_t index)
{
    return (static_cast<uint64_t>(version) << 32) | (static_cast<uint64_t>(region) << 16) |
           static_cast<uint64_t>(index);
}

void DecodeCookie(uint64_t cookie, uint32_t* version, uint32_t* region, uint32_t* index)
{
    *version = static_cast<uint32_t>(cookie >> 32);
    *region = static_cast<uint16_t>(cookie >> 16);
    *index = static_cast<uint16_t>(cookie);
}

}  // namespace

DirTree::DirTree(MetaStore* store, MetaAllocator* allocator) : store_(store), allocator_(allocator) {}

Status DirTree::BumpVersion(MetaBuf* buf)
{
    MetaBlockView view(buf->data);
    view.set_sequence(view.sequence() + 1);
    view.set_version_field(view.version_field() + 1);
    view.RecomputeCrc();
    return Status::Ok();
}

Status DirTree::FindInBlock(const MetaBuf& buf, std::string_view name, SlotPos* pos,
                            DirEntryModel* out) const
{
    const MetaBlockView view(buf.data);
    const uint8_t* inline_base = buf.data + kOfsInlinePayload;
    for (uint32_t i = 0; i < view.inline_count(); ++i) {
        const DirEntryView entry(const_cast<uint8_t*>(inline_base) + i * kDirEntrySize);
        if (entry.state() != DirEntryView::kSlotUsed) {
            continue;
        }
        if (entry.name_len() == name.size() &&
            std::memcmp(entry.raw() + 0x1C, name.data(), name.size()) == 0) {
            if (out != nullptr) {
                entry.Load(out);
            }
            if (pos != nullptr) {
                pos->found = true;
                pos->inline_region = true;
                pos->index = i;
            }
            return Status::Ok();
        }
    }
    return Status::Error(Code::Enoent, "not found");
}

Status DirTree::WalkPages(Gva dir, std::string_view name, SlotPos* pos, DirEntryModel* out) const
{
    MetaBuf buf;
    Status s = store_->ReadBlock(dir, buf.data);
    if (s.IsError()) {
        return s;
    }
    const MetaBlockView view(buf.data);
    Gva page_gva = view.payload_gva();
    const uint64_t hash = HashName(name);
    uint32_t ordinal = 1;
    while (!page_gva.IsZero()) {
        PageBuf page;
        s = store_->ReadPage(page_gva, page.data);
        if (s.IsError()) {
            return s;
        }
        const PageView pv(page.data);
        if (!pv.CrcOk()) {
            return Status::Error(Code::Eio, "dir page crc mismatch");
        }
        uint32_t probe = static_cast<uint32_t>(hash % kDirSlotsPerPage);
        for (uint32_t steps = 0; steps < kDirSlotsPerPage; ++steps) {
            const uint32_t idx = (probe + steps) % kDirSlotsPerPage;
            const DirEntryView entry(pv.slot(idx, kDirEntrySize));
            if (entry.state() == DirEntryView::kSlotEmpty) {
                break;
            }
            if (entry.state() == DirEntryView::kSlotUsed && entry.name_len() == name.size() &&
                std::memcmp(entry.raw() + 0x1C, name.data(), name.size()) == 0) {
                if (out != nullptr) {
                    entry.Load(out);
                }
                if (pos != nullptr) {
                    pos->found = true;
                    pos->inline_region = false;
                    pos->index = idx;
                    pos->page = page_gva;
                }
                return Status::Ok();
            }
        }
        page_gva = pv.next_gva();
        ordinal += 1;
        (void)ordinal;
    }
    return Status::Error(Code::Enoent, "not found");
}

Status DirTree::Lookup(Gva dir, std::string_view name, DirEntryModel* out)
{
    Status s = ValidateName(name);
    if (s.IsError()) {
        return s;
    }
    MetaBuf buf;
    s = store_->ReadBlock(dir, buf.data);
    if (s.IsError()) {
        return s;
    }
    const MetaBlockView view(buf.data);
    if (view.record_type() != kRecordDir) {
        return Status::Error(Code::Einval, "not a directory");
    }
    if (!view.HeaderCrcOk()) {
        return Status::Error(Code::Eio, "metablock crc mismatch");
    }
    s = FindInBlock(buf, name, nullptr, out);
    if (s.IsOk()) {
        return Status::Ok();
    }
    return WalkPages(dir, name, nullptr, out);
}

Status DirTree::AppendPage(Gva dir, MetaBuf* buf, Gva* new_page)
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
        s = store_->WriteBlock(dir, buf->data);
        if (s.IsError()) {
            return s;
        }
        tail = page_gva;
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
    pv.set_owner_gva(dir);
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

Status DirTree::Insert(Gva dir, const DirEntryModel& entry)
{
    Status s = ValidateName(entry.name);
    if (s.IsError()) {
        return s;
    }
    MetaBuf buf;
    s = store_->ReadBlock(dir, buf.data);
    if (s.IsError()) {
        return s;
    }
    MetaBlockView view(buf.data);
    if (view.record_type() != kRecordDir) {
        return Status::Error(Code::Einval, "not a directory");
    }
    if (!view.HeaderCrcOk()) {
        return Status::Error(Code::Eio, "metablock crc mismatch");
    }
    s = FindInBlock(buf, entry.name, nullptr, nullptr);
    bool exists = s.IsOk();
    if (!exists) {
        s = WalkPages(dir, entry.name, nullptr, nullptr);
        exists = s.IsOk();
    }
    if (exists) {
        return Status::Error(Code::Eexists, "entry already exists");
    }

    DirEntryModel stored = entry;
    stored.name_hash = HashName(entry.name);
    stored.state = DirEntryView::kSlotUsed;

    if (view.inline_count() < kInlineDirEntries) {
        DirEntryView slot(buf.data + kOfsInlinePayload + view.inline_count() * kDirEntrySize);
        slot.Store(stored);
        view.set_inline_count(view.inline_count() + 1);
        BumpVersion(&buf);
        return store_->WriteBlock(dir, buf.data);
    }

    Gva page_gva = view.payload_gva();
    const uint64_t hash = stored.name_hash;
    while (!page_gva.IsZero()) {
        PageBuf page;
        s = store_->ReadPage(page_gva, page.data);
        if (s.IsError()) {
            return s;
        }
        PageView pv(page.data);
        uint32_t probe = static_cast<uint32_t>(hash % kDirSlotsPerPage);
        for (uint32_t steps = 0; steps < kDirSlotsPerPage; ++steps) {
            const uint32_t idx = (probe + steps) % kDirSlotsPerPage;
            DirEntryView slot(pv.slot(idx, kDirEntrySize));
            if (slot.state() == DirEntryView::kSlotEmpty ||
                slot.state() == DirEntryView::kSlotTombstone) {
                const uint8_t before = slot.state();
                slot.Store(stored);
                if (before == DirEntryView::kSlotEmpty) {
                    pv.set_count(pv.count() + 1);
                }
                pv.RecomputeCrc();
                s = store_->WritePage(page_gva, page.data);
                if (s.IsError()) {
                    return s;
                }
                BumpVersion(&buf);
                return store_->WriteBlock(dir, buf.data);
            }
        }
        page_gva = pv.next_gva();
    }

    Gva new_page;
    s = AppendPage(dir, &buf, &new_page);
    if (s.IsError()) {
        return s;
    }
    PageBuf page;
    s = store_->ReadPage(new_page, page.data);
    if (s.IsError()) {
        return s;
    }
    PageView pv(page.data);
    const uint32_t slot_idx = static_cast<uint32_t>(stored.name_hash % kDirSlotsPerPage);
    DirEntryView slot(pv.slot(slot_idx, kDirEntrySize));
    slot.Store(stored);
    pv.set_count(pv.count() + 1);
    pv.RecomputeCrc();
    s = store_->WritePage(new_page, page.data);
    if (s.IsError()) {
        return s;
    }
    BumpVersion(&buf);
    return store_->WriteBlock(dir, buf.data);
}

Status DirTree::Remove(Gva dir, std::string_view name)
{
    Status s = ValidateName(name);
    if (s.IsError()) {
        return s;
    }
    MetaBuf buf;
    s = store_->ReadBlock(dir, buf.data);
    if (s.IsError()) {
        return s;
    }
    MetaBlockView view(buf.data);
    if (view.record_type() != kRecordDir) {
        return Status::Error(Code::Einval, "not a directory");
    }
    if (!view.HeaderCrcOk()) {
        return Status::Error(Code::Eio, "metablock crc mismatch");
    }
    SlotPos pos;
    s = FindInBlock(buf, name, &pos, nullptr);
    if (s.IsOk() && pos.found) {
        const uint32_t count = view.inline_count();
        uint8_t* base = buf.data + kOfsInlinePayload;
        if (pos.index + 1 < count) {
            std::memmove(base + pos.index * kDirEntrySize, base + (pos.index + 1) * kDirEntrySize,
                         (count - pos.index - 1) * kDirEntrySize);
        }
        std::memset(base + (count - 1) * kDirEntrySize, 0, kDirEntrySize);
        view.set_inline_count(count - 1);
        BumpVersion(&buf);
        return store_->WriteBlock(dir, buf.data);
    }
    s = WalkPages(dir, name, &pos, nullptr);
    if (s.IsError() || !pos.found) {
        return Status::Error(Code::Enoent, "entry not found");
    }
    PageBuf page;
    s = store_->ReadPage(pos.page, page.data);
    if (s.IsError()) {
        return s;
    }
    PageView pv(page.data);
    DirEntryView slot(pv.slot(pos.index, kDirEntrySize));
    const uint16_t keep_len = slot.name_len();
    const uint64_t keep_hash = slot.name_hash();
    slot.set_state(DirEntryView::kSlotTombstone);
    slot.set_child_gva(Gva());
    slot.set_name_len(0);
    (void)keep_len;
    (void)keep_hash;
    pv.set_count(pv.count() - 1);
    pv.RecomputeCrc();
    s = store_->WritePage(pos.page, page.data);
    if (s.IsError()) {
        return s;
    }
    BumpVersion(&buf);
    return store_->WriteBlock(dir, buf.data);
}

Status DirTree::ReadDir(Gva dir, uint64_t cookie, std::vector<DirEntryModel>* out, uint32_t limit,
                        uint64_t* next_cookie)
{
    if (out == nullptr || next_cookie == nullptr || limit == 0) {
        return Status::Error(Code::Einval, "invalid readdir params");
    }
    MetaBuf buf;
    Status s = store_->ReadBlock(dir, buf.data);
    if (s.IsError()) {
        return s;
    }
    MetaBlockView view(buf.data);
    if (view.record_type() != kRecordDir) {
        return Status::Error(Code::Einval, "not a directory");
    }
    if (!view.HeaderCrcOk()) {
        return Status::Error(Code::Eio, "metablock crc mismatch");
    }
    const uint32_t current_version = static_cast<uint32_t>(view.version_field());
    uint32_t start_version = 0;
    uint32_t region = 0;
    uint32_t index = 0;
    if (cookie != 0) {
        DecodeCookie(cookie, &start_version, &region, &index);
        if (start_version != current_version) {
            return Status::Error(Code::Eagain, "dir version changed");
        }
    }
    out->clear();
    uint32_t emitted = 0;
    if (region == 0) {
        const uint8_t* base = buf.data + kOfsInlinePayload;
        for (uint32_t i = index; i < view.inline_count() && emitted < limit; ++i) {
            const DirEntryView entry(const_cast<uint8_t*>(base) + i * kDirEntrySize);
            if (entry.state() != DirEntryView::kSlotUsed) {
                continue;
            }
            DirEntryModel model;
            entry.Load(&model);
            out->push_back(std::move(model));
            emitted += 1;
            index = i + 1;
        }
        if (emitted < limit && index >= view.inline_count()) {
            region = 1;
            index = 0;
        }
    }
    if (region >= 1 && emitted < limit) {
        Gva page_gva = view.payload_gva();
        uint32_t ordinal = 1;
        while (!page_gva.IsZero() && emitted < limit) {
            if (ordinal == region) {
                PageBuf page;
                s = store_->ReadPage(page_gva, page.data);
                if (s.IsError()) {
                    return s;
                }
                const PageView pv(page.data);
                if (!pv.CrcOk()) {
                    return Status::Error(Code::Eio, "dir page crc mismatch");
                }
                for (uint32_t idx = index; idx < kDirSlotsPerPage && emitted < limit; ++idx) {
                    const DirEntryView entry(pv.slot(idx, kDirEntrySize));
                    if (entry.state() != DirEntryView::kSlotUsed) {
                        continue;
                    }
                    DirEntryModel model;
                    entry.Load(&model);
                    out->push_back(std::move(model));
                    emitted += 1;
                    index = idx + 1;
                }
                if (index >= kDirSlotsPerPage) {
                    page_gva = pv.next_gva();
                    region = ordinal + 1;
                    index = 0;
                    ordinal += 1;
                    continue;
                }
                if (emitted >= limit) {
                    break;
                }
                page_gva = pv.next_gva();
                region = ordinal + 1;
                index = 0;
                ordinal += 1;
                continue;
            }
            PageBuf page;
            s = store_->ReadPage(page_gva, page.data);
            if (s.IsError()) {
                return s;
            }
            const PageView pv(page.data);
            page_gva = pv.next_gva();
            ordinal += 1;
        }
    }
    if (emitted < limit) {
        *next_cookie = 0;
    } else {
        *next_cookie = EncodeCookie(current_version, region, index);
    }
    return Status::Ok();
}

}  // namespace jsfs::meta
