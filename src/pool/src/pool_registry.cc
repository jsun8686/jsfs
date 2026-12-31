#include "pool_registry.h"

#include "mf_pool_backend.h"
#include "simu_pool_backend.h"

namespace jsfs::pool {

std::unique_ptr<IPoolBackend> CreatePoolBackend(std::string_view name)
{
    if (name == "simu") {
        return std::make_unique<SimuPoolBackend>();
    }
    if (name == "mf") {
        return std::make_unique<MfPoolBackend>();
    }
    return nullptr;
}

}  // namespace jsfs::pool
