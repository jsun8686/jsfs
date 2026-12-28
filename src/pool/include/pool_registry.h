#pragma once

#include <memory>
#include <string_view>

#include "pool_backend.h"

namespace jsfs::pool {

std::unique_ptr<IPoolBackend> CreatePoolBackend(std::string_view name);

}  // namespace jsfs::pool
