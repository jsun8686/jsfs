#pragma once

#include <cstdint>

#include "fs_client.h"
#include "jsfs.h"
#include "status.h"

namespace jsfs::client {

Status SubmitBatch(File* file, const jsfs_io_seg_t* segs, uint32_t count, uint32_t addr_type,
                   void* stream);

}  // namespace jsfs::client
