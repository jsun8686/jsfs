#include "plan_builder.h"

#include <algorithm>
#include <cstring>

#include "layout.h"

namespace jsfs::client {

Status CompileReadPlan(meta::MetaStore* store, meta::ExtentTree* extents, Gva file, ReadPlan* out)
{
    if (store == nullptr || extents == nullptr || out == nullptr) {
        return Status::Error(Code::Einval, "invalid args");
    }
    meta::MetaBuf buf;
    Status s = store->ReadBlock(file, buf.data);
    if (s.IsError()) {
        return s;
    }
    const meta::MetaBlockView view(buf.data);
    if (!view.HeaderCrcOk()) {
        return Status::Error(Code::Eio, "metablock crc mismatch");
    }
    out->segs.clear();
    out->file_size = view.size();
    out->layout_epoch = view.version_field();

    std::vector<meta::ExtentModel> models;
    s = extents->LoadPlan(file, &models);
    if (s.IsError()) {
        return s;
    }
    std::sort(models.begin(), models.end(),
              [](const meta::ExtentModel& a, const meta::ExtentModel& b) {
                  return a.logical_start < b.logical_start;
              });

    uint64_t covered = 0;
    for (const meta::ExtentModel& model : models) {
        if (model.state == meta::kExtentFree || model.state == meta::kExtentDeleting ||
            model.state == meta::kExtentAllocated || model.valid_kind != meta::kValidRange ||
            model.valid_len == 0) {
            continue;
        }
        const uint64_t ext_start = model.logical_start * meta::kChunkSize;
        const uint64_t data_begin = ext_start + model.valid_off;
        const uint64_t data_end = data_begin + model.valid_len;
        if (data_begin > covered) {
            PlanSeg zero;
            zero.file_off = covered;
            zero.len = data_begin - covered;
            zero.is_zero = true;
            out->segs.push_back(zero);
            covered = data_begin;
        }
        if (data_end > covered) {
            PlanSeg data;
            data.file_off = covered;
            data.pool_gva = model.data_gva + (covered - ext_start);
            data.len = data_end - covered;
            data.is_zero = false;
            out->segs.push_back(data);
            covered = data_end;
        }
    }
    if (covered < out->file_size) {
        PlanSeg zero;
        zero.file_off = covered;
        zero.len = out->file_size - covered;
        zero.is_zero = true;
        out->segs.push_back(zero);
    }
    return Status::Ok();
}

}  // namespace jsfs::client
