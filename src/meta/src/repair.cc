#include "repair.h"

#include "dir_tree.h"
#include "layout.h"

namespace jsfs::meta {

namespace {

constexpr uint64_t kScanLimit = 100000;

void ScanDirPages(MetaStore& store, const MetaBuf& buf, std::set<Gva>* visited,
                  std::vector<Gva>* children, RepairReport* report)
{
    const MetaBlockView view(buf.data);
    Gva page_gva = view.payload_gva();
    while (!page_gva.IsZero()) {
        if (visited->count(page_gva) != 0) {
            break;
        }
        visited->insert(page_gva);
        PageBuf page;
        if (store.ReadPage(page_gva, page.data).IsError()) {
            report->pages_bad += 1;
            report->bad_addresses.push_back(page_gva);
            break;
        }
        const PageView pv(page.data);
        report->pages_scanned += 1;
        if (!pv.CrcOk()) {
            report->pages_bad += 1;
            report->bad_addresses.push_back(page_gva);
        } else {
            for (uint32_t i = 0; i < kDirSlotsPerPage; ++i) {
                const DirEntryView entry(pv.slot(i, kDirEntrySize));
                if (entry.state() == DirEntryView::kSlotUsed) {
                    children->push_back(entry.child_gva());
                }
            }
        }
        page_gva = pv.next_gva();
    }
}

void ScanExtentPages(MetaStore& store, const MetaBuf& buf, std::set<Gva>* visited,
                     RepairReport* report)
{
    const MetaBlockView view(buf.data);
    Gva page_gva = view.payload_gva();
    while (!page_gva.IsZero()) {
        if (visited->count(page_gva) != 0) {
            break;
        }
        visited->insert(page_gva);
        PageBuf page;
        if (store.ReadPage(page_gva, page.data).IsError()) {
            report->pages_bad += 1;
            report->bad_addresses.push_back(page_gva);
            break;
        }
        const PageView pv(page.data);
        report->pages_scanned += 1;
        if (!pv.CrcOk()) {
            report->pages_bad += 1;
            report->bad_addresses.push_back(page_gva);
        }
        page_gva = pv.next_gva();
    }
}

}  // namespace

Status RepairScan(MetaStore& store, Gva root, RepairReport* report)
{
    if (report == nullptr) {
        return Status::Error(Code::Einval, "report is null");
    }
    report->blocks_scanned = 0;
    report->pages_scanned = 0;
    report->blocks_bad = 0;
    report->pages_bad = 0;
    report->bad_addresses.clear();

    std::set<Gva> visited;
    std::vector<Gva> pending{root};
    visited.insert(root);
    while (!pending.empty()) {
        if (report->blocks_scanned + report->pages_scanned > kScanLimit) {
            return Status::Error(Code::Ebusy, "scan limit reached");
        }
        const Gva current = pending.back();
        pending.pop_back();
        MetaBuf buf;
        if (store.ReadBlock(current, buf.data).IsError()) {
            report->blocks_bad += 1;
            report->bad_addresses.push_back(current);
            continue;
        }
        const MetaBlockView view(buf.data);
        report->blocks_scanned += 1;
        if (!view.HeaderCrcOk()) {
            report->blocks_bad += 1;
            report->bad_addresses.push_back(current);
            continue;
        }
        if (view.record_type() == kRecordDir) {
            std::vector<Gva> children;
            for (uint32_t i = 0; i < view.inline_count(); ++i) {
                const DirEntryView entry(buf.data + kOfsInlinePayload + i * kDirEntrySize);
                if (entry.state() == DirEntryView::kSlotUsed) {
                    children.push_back(entry.child_gva());
                }
            }
            ScanDirPages(store, buf, &visited, &children, report);
            for (const Gva child : children) {
                if (visited.insert(child).second) {
                    pending.push_back(child);
                }
            }
        } else if (view.record_type() == kRecordFile) {
            ScanExtentPages(store, buf, &visited, report);
        }
    }
    return Status::Ok();
}

}  // namespace jsfs::meta
