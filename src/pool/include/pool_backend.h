#pragma once

#include <cstdint>
#include <string>

#include "gva.h"
#include "status.h"

namespace jsfs::pool {

class PooldClient;

enum class Media { HOST, DEVICE };

enum class AddrType : uint32_t {
    kGva = 0,
    kHost = 1,
    kDevice = 2,
};

struct GvaInfo {
    Gva gva;
    uint32_t owner_rank = 0;
    uint64_t size = 0;
};

struct LocalView {
    void* ptr = nullptr;
    uint32_t rank = 0;
};

struct PoolConfig {
    uint64_t fsid = 0;
    uint32_t world_size = 1;
    uint32_t rank_id = 0;
    uint64_t max_dram_size = 0;
    uint64_t max_hbm_size = 0;
    std::string data_dir;
    std::string store_url;
    PooldClient* poold = nullptr;
};

struct DeviceBatchDesc {
    const uint64_t* sources = nullptr;
    const uint64_t* destinations = nullptr;
    const uint64_t* data_sizes = nullptr;
    uint32_t batch_size = 0;
    uint32_t src_type = static_cast<uint32_t>(AddrType::kGva);
    uint32_t dst_type = static_cast<uint32_t>(AddrType::kGva);
};

struct HostBatchDesc {
    const uint64_t* src = nullptr;
    const uint64_t* dst = nullptr;
    const uint64_t* sizes = nullptr;
    uint32_t count = 0;
    uint32_t flags = 0;
};

class IPoolBackend {
public:
    virtual ~IPoolBackend() = default;

    virtual Status Join(const PoolConfig& config) = 0;
    virtual Status Allocate(uint64_t size_2m_aligned, Media media, GvaInfo* out) = 0;
    virtual Status GvaToLocalPtr(Gva gva, LocalView* out) = 0;
    virtual Status Copy(Gva src, Gva dst, uint64_t size, uint32_t flags) = 0;
    virtual Status BatchCopy(const HostBatchDesc& batch) = 0;
    virtual Status DeviceBatchCopy(const DeviceBatchDesc& batch, void* stream) = 0;
    virtual Status RegisterBuffer(void* ptr, uint64_t size, AddrType type) = 0;
    virtual Status UnregisterBuffer(void* ptr) = 0;
    virtual Status Wait() = 0;
    virtual Status Shutdown() = 0;
};

}  // namespace jsfs::pool
