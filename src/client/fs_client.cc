#include "fs_client.h"

#include <chrono>
#include <cstring>

namespace jsfs::client {

namespace {

uint64_t NowNs()
{
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(now).count());
}

std::vector<std::string> SplitPath(const std::string& path)
{
    std::vector<std::string> parts;
    std::string current;
    for (char c : path) {
        if (c == '/') {
            if (!current.empty()) {
                parts.push_back(current);
                current.clear();
            }
        } else {
            current.push_back(c);
        }
    }
    if (!current.empty()) {
        parts.push_back(current);
    }
    return parts;
}

}  // namespace

File::File(Session* session, Gva ino, uint32_t flags)
    : session_(session), ino_(ino), flags_(flags) {}

File::~File()
{
    if (!closed_) {
        Close(0);
    }
}

Status File::Open(Session* session, const std::string& path, uint32_t flags,
                  std::unique_ptr<File>* out)
{
    if (session == nullptr || out == nullptr || path.empty()) {
        return Status::Error(Code::Einval, "invalid args");
    }
    if (flags == 0 || (flags & ~(JSFS_OPEN_READ | JSFS_OPEN_WRITE | JSFS_OPEN_STRICT)) != 0) {
        return Status::Error(Code::Einval, "invalid open flags");
    }
    const std::vector<std::string> parts = SplitPath(path);
    if (parts.empty()) {
        return Status::Error(Code::Enotdir, "root is a directory");
    }

    Gva current = session->root_gva();
    for (size_t i = 0; i < parts.size(); ++i) {
        meta::DirEntryModel entry;
        Status s = session->dir_tree()->Lookup(current, parts[i], &entry);
        if (s.IsError()) {
            return s;
        }
        const bool last = i + 1 == parts.size();
        meta::MetaBuf buf;
        s = session->store()->ReadBlock(entry.child_gva, buf.data);
        if (s.IsError()) {
            return s;
        }
        const meta::MetaBlockView view(buf.data);
        if (!view.HeaderCrcOk()) {
            return Status::Error(Code::Eio, "metablock crc mismatch");
        }
        if (!last) {
            if (view.record_type() != meta::kRecordDir) {
                return Status::Error(Code::Enotdir, "path component not a directory");
            }
            current = entry.child_gva;
        } else {
            if (view.record_type() != meta::kRecordFile) {
                return Status::Error(Code::Enotdir, "target is not a file");
            }
            current = entry.child_gva;
        }
    }

    auto file = std::make_unique<File>(session, current, flags);
    Status s = file->BumpSessionRefs(1);
    if (s.IsError()) {
        return s;
    }
    s = CompileReadPlan(session->store(), session->extent_tree(), current, &file->plan_);
    if (s.IsError()) {
        file->BumpSessionRefs(-1);
        return s;
    }
    *out = std::move(file);
    return Status::Ok();
}

Status File::BumpSessionRefs(int32_t delta)
{
    meta::MetaBuf buf;
    Status s = session_->store()->ReadBlock(ino_, buf.data);
    if (s.IsError()) {
        return s;
    }
    meta::MetaBlockView view(buf.data);
    if (!view.HeaderCrcOk()) {
        return Status::Error(Code::Eio, "metablock crc mismatch");
    }
    const uint32_t refs = view.session_refs();
    if (delta < 0 && refs == 0) {
        return Status::Ok();
    }
    view.set_session_refs(delta > 0 ? refs + static_cast<uint32_t>(delta)
                                    : refs - static_cast<uint32_t>(-delta));
    view.RecomputeCrc();
    return session_->store()->WriteBlock(ino_, buf.data);
}

Status File::Close(uint32_t flags)
{
    (void)flags;
    if (closed_) {
        return Status::Ok();
    }
    closed_ = true;
    clear_write_window();
    const Status s = BumpSessionRefs(-1);
    if (s.IsError()) {
        return s;
    }
    return Status::Ok();
}

Status File::PrepareWrite(uint64_t offset, uint64_t length)
{
    if ((flags_ & JSFS_OPEN_WRITE) == 0) {
        return Status::Error(Code::EpermWrite, "file not opened for write");
    }
    if (length == 0) {
        return Status::Ok();
    }
    const uint64_t end = offset + length;
    const uint64_t need_chunks = (end + meta::kChunkSize - 1) / meta::kChunkSize;

    std::vector<meta::ExtentModel> models;
    Status s = session_->extent_tree()->LoadPlan(ino_, &models);
    if (s.IsError()) {
        return s;
    }
    std::sort(models.begin(), models.end(),
              [](const meta::ExtentModel& a, const meta::ExtentModel& b) {
                  return a.logical_start < b.logical_start;
              });
    uint64_t covered = 0;
    std::vector<meta::ExtentModel> sorted = models;
    for (const meta::ExtentModel& model : sorted) {
        if (model.state == meta::kExtentFree || model.state == meta::kExtentDeleting) {
            continue;
        }
        covered = std::max(covered, model.logical_start + model.chunk_count);
    }
    if (covered < need_chunks) {
        const uint64_t chunks = need_chunks - covered;
        pool::GvaInfo data_block;
        s = session_->allocator()->AllocData(chunks * meta::kChunkSize, &data_block);
        if (s.IsError()) {
            return s;
        }
        meta::ExtentModel model;
        model.logical_start = covered;
        model.chunk_count = static_cast<uint32_t>(chunks);
        model.state = meta::kExtentAllocated;
        model.data_gva = data_block.gva;
        model.owner_rank = data_block.owner_rank;
        model.valid_kind = meta::kValidRange;
        model.physical_length = chunks * meta::kChunkSize;
        model.block_generation = 1;
        model.valid_off = 0;
        model.valid_len = 0;
        s = session_->extent_tree()->AddExtent(ino_, model);
        if (s.IsError()) {
            return s;
        }
        sorted.push_back(model);
    }

    s = session_->extent_tree()->LoadPlan(ino_, &prepared_);
    if (s.IsError()) {
        return s;
    }
    std::sort(prepared_.begin(), prepared_.end(),
              [](const meta::ExtentModel& a, const meta::ExtentModel& b) {
                  return a.logical_start < b.logical_start;
              });
    prepare_off_ = offset;
    prepare_len_ = length;
    max_write_end_ = 0;

    s = CompileReadPlan(session_->store(), session_->extent_tree(), ino_, &plan_);
    if (s.IsError()) {
        return s;
    }
    return Status::Ok();
}

Status File::Commit()
{
    if (!has_write_window()) {
        return Status::Ok();
    }
    meta::MetaBuf buf;
    Status s = session_->store()->ReadBlock(ino_, buf.data);
    if (s.IsError()) {
        return s;
    }
    meta::MetaBlockView view(buf.data);
    if (!view.HeaderCrcOk()) {
        return Status::Error(Code::Eio, "metablock crc mismatch");
    }
    const uint64_t old_size = view.size();
    const uint64_t new_size = std::max(old_size, max_write_end_);
    s = session_->extent_tree()->CommitValid(ino_, new_size, NowNs());
    if (s.IsError()) {
        return s;
    }
    clear_write_window();
    s = CompileReadPlan(session_->store(), session_->extent_tree(), ino_, &plan_);
    if (s.IsError()) {
        return s;
    }
    control::StoreClient* store = session_->control_store();
    if (store != nullptr) {
        (void)store->Set(session_->InvalKey(ino_.Value()), std::to_string(plan_.layout_epoch));
    }
    return Status::Ok();
}

Status File::Refresh(uint64_t expected_layout, bool* changed)
{
    meta::BlockHead head;
    bool crc_ok = true;
    Status s = session_->store()->ProbeHead(ino_, &head, &crc_ok);
    if (s.IsError()) {
        return s;
    }
    if (!crc_ok) {
        return Status::Error(Code::Eio, "metablock crc mismatch");
    }
    if (expected_layout != 0 && expected_layout != head.version_field) {
        return Status::Error(Code::Estale, "layout epoch mismatch");
    }
    if (head.version_field != plan_.layout_epoch) {
        s = CompileReadPlan(session_->store(), session_->extent_tree(), ino_, &plan_);
        if (s.IsError()) {
            return s;
        }
        if (changed != nullptr) {
            *changed = true;
        }
        return Status::Ok();
    }
    if (changed != nullptr) {
        *changed = false;
    }
    return Status::Ok();
}

Session* File::session() const
{
    return session_;
}

Gva File::ino() const
{
    return ino_;
}

uint32_t File::flags() const
{
    return flags_;
}

const ReadPlan* File::read_plan() const
{
    return &plan_;
}

uint64_t File::layout_epoch() const
{
    return plan_.layout_epoch;
}

const std::vector<meta::ExtentModel>& File::prepared_extents() const
{
    return prepared_;
}

bool File::has_write_window() const
{
    return prepare_len_ != 0;
}

uint64_t File::prepare_offset() const
{
    return prepare_off_;
}

uint64_t File::prepare_length() const
{
    return prepare_len_;
}

uint64_t File::max_write_end() const
{
    return max_write_end_;
}

void File::set_max_write_end(uint64_t end)
{
    max_write_end_ = std::max(max_write_end_, end);
}

void File::clear_write_window()
{
    prepared_.clear();
    prepare_off_ = 0;
    prepare_len_ = 0;
    max_write_end_ = 0;
}

}  // namespace jsfs::client
