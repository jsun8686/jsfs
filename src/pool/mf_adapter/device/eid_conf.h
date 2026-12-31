#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "status.h"

namespace jsfs::pool {

constexpr uint32_t kEidLen = 16;

Status FindEidByDevice(const std::string& rootinfo_path, uint32_t device_id,
                       std::vector<uint8_t>* out);

std::string DefaultRootInfoPath();

}  // namespace jsfs::pool
