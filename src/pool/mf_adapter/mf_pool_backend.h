#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "pool_backend.h"

namespace jsfs::pool {

constexpr uint32_t kEngineRoundSize = 1024;
constexpr uint32_t kEngineOutstandingLimit = 4096;
constexpr uint32_t kEngineTicketSlots = 32;
constexpr uint32_t kEngineInvalidSeg = 0xFFFFFFFFu;

struct BatchTicket {
    uint64_t batch_id = 0;
    uint64_t submit_ns = 0;
    uint64_t complete_ns = 0;
    uint32_t segs_total = 0;
    uint32_t segs_done = 0;
    uint32_t segs_failed = 0;
    uint32_t rounds_total = 0;
    uint32_t rounds_done = 0;
    uint32_t error_code = 0;
    uint32_t error_seg = kEngineInvalidSeg;
};

struct EngineCounters {
    uint64_t batches = 0;
    uint64_t validations = 0;
    uint64_t fingerprint_hits = 0;
    uint64_t rounds_executed = 0;
    uint64_t segments_copied = 0;
};

struct RoundSegment {
    void* src = nullptr;
    void* dst = nullptr;
    uint64_t size = 0;
    uint32_t seg_index = 0;
    uint64_t src_gva = 0;
    uint64_t dst_gva = 0;
    uint32_t src_type = static_cast<uint32_t>(AddrType::kGva);
    uint32_t dst_type = static_cast<uint32_t>(AddrType::kGva);
    bool is_zero = false;
};

class IRoundExecutor {
public:
    virtual ~IRoundExecutor() = default;
    virtual Status ExecuteRound(const RoundSegment* segments, uint32_t count,
                                uint32_t* failed_index) = 0;
};

class MfPoolBackend final : public IPoolBackend {
public:
    MfPoolBackend();
    ~MfPoolBackend() override;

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

    EngineCounters counters() const;
    Status QueryTicket(uint64_t batch_id, BatchTicket* out) const;
    Status QueryLastTicket(BatchTicket* out) const;

    void SetRoundExecutorForTest(std::shared_ptr<IRoundExecutor> executor);
    void DebugAddInflight(uint64_t segments);
    void DebugClearInflight();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace jsfs::pool
