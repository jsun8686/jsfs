#include "pool_registry.h"

#include "shm_pool_backend.h"

#if JSFS_WITH_MF
#include "mf_pool_backend.h"
#endif

namespace jsfs::pool {

std::unique_ptr<IPoolBackend> CreatePoolBackend(std::string_view name)
{
    if (name == "posix_shm") {
        return std::make_unique<ShmPoolBackend>();
    }
#if JSFS_WITH_MF
    if (name == "mf") {
        return std::make_unique<MfPoolBackend>();
    }
#endif
    return nullptr;
}

}  // namespace jsfs::pool
