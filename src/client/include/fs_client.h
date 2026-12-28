#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "gva.h"
#include "jsfs.h"
#include "layout.h"
#include "plan_builder.h"
#include "session.h"
#include "status.h"

namespace jsfs::client {

class File {
public:
    File(Session* session, Gva ino, uint32_t flags);
    ~File();

    static Status Open(Session* session, const std::string& path, uint32_t flags,
                       std::unique_ptr<File>* out);

    Status Close(uint32_t flags);
    Status PrepareWrite(uint64_t offset, uint64_t length);
    Status Commit();
    Status Refresh(uint64_t expected_layout, bool* changed);

    Session* session() const;
    Gva ino() const;
    uint32_t flags() const;
    const ReadPlan* read_plan() const;
    uint64_t layout_epoch() const;

    const std::vector<meta::ExtentModel>& prepared_extents() const;
    bool has_write_window() const;
    uint64_t prepare_offset() const;
    uint64_t prepare_length() const;
    uint64_t max_write_end() const;
    void set_max_write_end(uint64_t end);
    void clear_write_window();

private:
    Status BumpSessionRefs(int32_t delta);

    Session* session_ = nullptr;
    Gva ino_;
    uint32_t flags_ = 0;
    ReadPlan plan_;
    std::vector<meta::ExtentModel> prepared_;
    uint64_t prepare_off_ = 0;
    uint64_t prepare_len_ = 0;
    uint64_t max_write_end_ = 0;
    bool closed_ = false;
};

}  // namespace jsfs::client
