#pragma once

#include <cstdint>
#include <string>

#include "pool_backend.h"

namespace jsfs::pool {

class PooldClient;

class ShmPoolBackend final : public IPoolBackend {
public:
    ShmPoolBackend();
    ~ShmPoolBackend() override;
    Status Join(const PoolConfig& config) override;
    Status Allocate(uint64_t size_2m_aligned, Media media, GvaInfo* out) override;
    Status GvaToLocalPtr(Gva gva, LocalView* out) override;
    Status Copy(Gva src, Gva dst, uint64_t size, uint32_t flags) override;
    Status BatchCopy(const HostBatchDesc& batch) override;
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
    Status CopyRaw(uint64_t src, uint64_t dst, uint64_t size);
    Status ResolveEnd(uint64_t addr, uint32_t type, uint64_t size, void** out);
    uint64_t SlotSize(const Endpoint& ep) const noexcept;
    uint64_t FileOffset(const Endpoint& ep) const noexcept;

    std::string path_;
    int fd_ = -1;
    void* map_ = nullptr;
    size_t map_size_ = 0;
    uint32_t world_ = 0;
    uint32_t rank_ = 0;
    uint64_t fsid_ = 0;
    uint64_t max_dram_ = 0;
    uint64_t max_hbm_ = 0;
    uint64_t host_file_base_ = 0;
    uint64_t device_file_base_ = 0;
    PooldClient* poold_ = nullptr;
    bool joined_ = false;
};

}  // namespace jsfs::pool
