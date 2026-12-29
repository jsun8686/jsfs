#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "status.h"

namespace jsfs::pool {

Status LoadEidConf(const std::string& path, uint32_t world,
                   std::vector<std::vector<uint8_t>>* out);

}  // namespace jsfs::pool
