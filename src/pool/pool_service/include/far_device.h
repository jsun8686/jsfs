#pragma once

#include <cstdint>
#include <vector>

#include "status.h"

namespace jsfs::pool {

class IFarDevice {
public:
    virtual ~IFarDevice() = default;

    virtual Status RegisterHostSegment(void* base, uint64_t size, std::vector<uint8_t>* desc) = 0;
    virtual Status Shutdown() = 0;
};

IFarDevice* CreateFarDevice();

}  // namespace jsfs::pool
