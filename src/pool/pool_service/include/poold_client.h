#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>

#include "pool_backend.h"
#include "status.h"

namespace jsfs::pool {

class PooldClient {
public:
    PooldClient();
    ~PooldClient();

    PooldClient(const PooldClient&) = delete;
    PooldClient& operator=(const PooldClient&) = delete;

    Status Connect(const std::string& host, uint16_t port);
    void Close();

    Status Create(uint64_t fsid, uint32_t world, uint64_t max_dram, uint64_t max_hbm);
    Status Join(uint64_t fsid, uint32_t requested_rank, uint32_t ttl_ms);
    Status Leave();
    Status Alloc(Media media, uint64_t size, GvaInfo* out);
    Status ReadRange(Gva gva, void* out, uint64_t size);
    Status WriteRange(Gva gva, const void* data, uint64_t size);
    Status Link(uint32_t device_id, const std::vector<uint8_t>& eid,
                uint32_t* far_device_out, std::vector<uint8_t>* desc_out);

    uint64_t session_id() const;
    uint32_t rank() const;
    uint32_t world() const;
    uint64_t max_dram() const;
    uint64_t max_hbm() const;

private:
    Status Call(uint16_t opcode, const std::vector<uint8_t>& payload, uint16_t* resp_opcode,
                std::vector<uint8_t>* resp_payload);
    void RenewLoop();

    int fd_ = -1;
    std::atomic<bool> running_{false};
    mutable std::mutex rpc_mutex_;
    uint32_t next_request_id_ = 1;
    uint64_t session_id_ = 0;
    uint32_t rank_ = 0;
    uint32_t world_ = 0;
    uint64_t max_dram_ = 0;
    uint64_t max_hbm_ = 0;
    uint32_t ttl_ms_ = 0;
    std::thread renew_thread_;
};

}  // namespace jsfs::pool
