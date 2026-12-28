#pragma once

#include <fuse_lowlevel.h>

namespace jsfs::daemon {

const struct fuse_lowlevel_ops* GetFuseOps();

}  // namespace jsfs::daemon
