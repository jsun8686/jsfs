#pragma once

#include <cstdint>
#include <vector>

#include "gva.h"
#include "pool_backend.h"
#include "status.h"

namespace jsfs::client {

class StreamMgr {
public:
    void Record(void* stream);
    void* last_stream() const;
    Status WaitAll(pool::IPoolBackend* backend) const;

private:
    void* last_ = nullptr;
};

}  // namespace jsfs::client
