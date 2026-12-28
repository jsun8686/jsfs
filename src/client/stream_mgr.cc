#include "stream_mgr.h"

namespace jsfs::client {

void StreamMgr::Record(void* stream)
{
    last_ = stream;
}

void* StreamMgr::last_stream() const
{
    return last_;
}

Status StreamMgr::WaitAll(pool::IPoolBackend* backend) const
{
    if (backend == nullptr) {
        return Status::Error(Code::Einval, "backend required");
    }
    return backend->Wait();
}

}  // namespace jsfs::client
