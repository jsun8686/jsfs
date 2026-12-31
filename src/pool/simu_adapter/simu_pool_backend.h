#pragma once

#include <cstdint>
#include <string>

#include "pool_backend.h"
#include "status.h"

namespace jsfs::pool {

class SimuPoolBackend final : public IPoolBackend {
public:
    SimuPoolBackend();
    ~SimuPoolBackend() override;

    SimuPoolBackend(const SimuPoolBackend&) = delete;
    SimuPoolBackend& operator=(const SimuPoolBackend&) = delete;

    Status Join(const PoolConfig& config) override;
    Status Allocate(uint64_t size_2m_aligned, Media media, GvaInfo* out) override;
    Status ReadRange(Gva gva, void* local, uint64_t size) override;
    Status WriteRange(Gva gva, const void* local, uint64_t size) override;
    Status DeviceBatchCopy(const DeviceBatchDesc& batch, void* stream) override;
    Status RegisterBuffer(void* ptr, uint64_t size, AddrType type) override;
    Status UnregisterBuffer(void* ptr) override;
    Status Wait() override;
    Status Shutdown() override;

private:
    struct Endpoint {
        bool device = false;
        uint32_t rank = 0;
        uint64_t offset = 0;
    };

    Status Decode(Gva gva, Endpoint* out) const;
    uint64_t SlotSize(const Endpoint& ep) const noexcept;
    Status CheckRange(const Endpoint& ep, uint64_t size) const;
    Status ResolveUserPtr(uint64_t addr, uint32_t type, void** out) const;

    bool joined_ = false;
    uint32_t world_ = 0;
    uint32_t rank_ = 0;
    uint64_t fsid_ = 0;
    uint64_t max_dram_ = 0;
    uint64_t max_hbm_ = 0;
    PooldClient* poold_ = nullptr;
};

}  // namespace jsfs::pool
