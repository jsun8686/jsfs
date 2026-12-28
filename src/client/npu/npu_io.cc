#include "npu_io.h"

#include <algorithm>
#include <cstring>
#include <vector>

#include "layout.h"

namespace jsfs::client {

namespace {

void FillZero(Session* session, uint64_t dva, uint64_t len)
{
    pool::LocalView view;
    if (session->backend()->GvaToLocalPtr(Gva::From(dva), &view).IsOk()) {
        std::memset(view.ptr, 0, static_cast<size_t>(len));
    }
}

}  // namespace

Status SubmitBatch(File* file, const jsfs_io_seg_t* segs, uint32_t count, void* stream)
{
    if (file == nullptr || (count > 0 && segs == nullptr)) {
        return Status::Error(Code::Einval, "invalid args");
    }
    Session* session = file->session();
    session->streams()->Record(stream);
    if (count == 0) {
        return Status::Ok();
    }

    std::vector<uint64_t> sources;
    std::vector<uint64_t> destinations;
    std::vector<uint64_t> sizes;

    for (uint32_t i = 0; i < count; ++i) {
        const jsfs_io_seg_t& seg = segs[i];
        if (seg.size == 0) {
            return Status::Error(Code::Einval, "segment size zero");
        }
        if (!session->DeviceBufferValid(seg.local_dva, seg.size)) {
            return Status::Error(Code::Einval, "segment dva outside device arena");
        }

        if (seg.is_write != 0) {
            if ((file->flags() & JSFS_OPEN_WRITE) == 0) {
                return Status::Error(Code::EpermWrite, "file not opened for write");
            }
            if (!file->has_write_window()) {
                return Status::Error(Code::EpermWrite, "write segment without prepare");
            }
            if (seg.file_offset < file->prepare_offset() ||
                seg.file_offset + seg.size > file->prepare_offset() + file->prepare_length()) {
                return Status::Error(Code::EpermWrite, "write segment outside prepared window");
            }
            const uint64_t seg_begin = seg.file_offset;
            const uint64_t seg_end = seg.file_offset + seg.size;
            for (const meta::ExtentModel& ext : file->prepared_extents()) {
                if (ext.state == meta::kExtentFree || ext.state == meta::kExtentDeleting) {
                    continue;
                }
                const uint64_t ext_start = ext.logical_start * meta::kChunkSize;
                const uint64_t ext_end = ext_start + ext.physical_length;
                const uint64_t lo = std::max(seg_begin, ext_start);
                const uint64_t hi = std::min(seg_end, ext_end);
                if (lo >= hi) {
                    continue;
                }
                sources.push_back(seg.local_dva + (lo - seg_begin));
                destinations.push_back(ext.data_gva.Value() + (lo - ext_start));
                sizes.push_back(hi - lo);
            }
            file->set_max_write_end(seg_end);
        } else {
            const ReadPlan* plan = file->read_plan();
            if (seg.file_offset + seg.size > plan->file_size) {
                return Status::Error(Code::Einval, "read segment beyond file size");
            }
            const uint64_t seg_begin = seg.file_offset;
            const uint64_t seg_end = seg.file_offset + seg.size;
            for (const PlanSeg& p : plan->segs) {
                const uint64_t lo = std::max(seg_begin, p.file_off);
                const uint64_t hi = std::min(seg_end, p.file_off + p.len);
                if (lo >= hi) {
                    continue;
                }
                if (p.is_zero) {
                    FillZero(session, seg.local_dva + (lo - seg_begin), hi - lo);
                } else {
                    sources.push_back(p.pool_gva.Value() + (lo - p.file_off));
                    destinations.push_back(seg.local_dva + (lo - seg_begin));
                    sizes.push_back(hi - lo);
                }
            }
        }
    }

    if (!sources.empty()) {
        pool::DeviceBatchDesc batch;
        batch.sources = sources.data();
        batch.destinations = destinations.data();
        batch.data_sizes = sizes.data();
        batch.batch_size = static_cast<uint32_t>(sources.size());
        Status s = session->backend()->DeviceBatchCopy(batch, stream);
        if (s.IsError()) {
            return s;
        }
    }
    return Status::Ok();
}

}  // namespace jsfs::client
