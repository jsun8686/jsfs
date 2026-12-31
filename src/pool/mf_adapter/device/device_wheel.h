#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "hcomm_loader.h"
#include "mf_pool_backend.h"
#include "status.h"

namespace jsfs::pool {

struct WheelHostConfig {
    int32_t device_id = 0;
    uint32_t rank = 0;
    uint32_t world = 0;
    uint32_t block_dim = 8;
    uint64_t host_gva_base = 0;
    uint64_t slot_size = 0;
    std::string rt_lib = "libascendcl.so";
    std::string hcomm_lib = "libhcomm.so";
    std::string fatbin;
    std::vector<uint8_t> self_eid;
    std::vector<std::vector<uint8_t>> peer_eids;
    uint64_t link_timeout_ms = 60000;
};

class DeviceWheel final : public IRoundExecutor {
public:
    DeviceWheel();
    ~DeviceWheel() override;

    Status Init(const WheelHostConfig& config);
    Status AttachPool(void* map, uint64_t own_slot_file_offset, uint64_t slot_size,
                      uint64_t desc_area_file_offset, uint64_t desc_stride);
    Status ArenaAlloc(uint64_t gva, uint64_t bytes);
    Status ArenaPtr(Gva gva, void** out) const;
    Status Shutdown();

    bool ready() const;

    Status ExecuteRound(const RoundSegment* segments, uint32_t count,
                        uint32_t* failed_index) override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace jsfs::pool
