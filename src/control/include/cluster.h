#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <thread>
#include <vector>

#include "control_store.h"
#include "store_client.h"

namespace jsfs::control {

struct MemberInfo {
    std::string fsid;
    uint32_t rank = 0;
    std::string endpoint;
};

using LeaderCb = std::function<void(bool leader)>;

class ClusterManager {
public:
    explicit ClusterManager(StoreClient* store);
    ~ClusterManager();

    Status Join(const std::string& fsid, uint32_t rank, const std::string& endpoint,
                uint32_t ttl_ms);
    Status Leave();
    Status Members(const std::string& fsid, std::vector<MemberInfo>* out);
    Status ElectLeader(const std::string& fsid, const std::string& scope, uint32_t ttl_ms,
                       LeaderCb cb);
    void StopLeader();

    bool IsLeader() const;

private:
    void HeartbeatLoop();
    void LeaderLoop();

    StoreClient* store_ = nullptr;

    std::string member_key_;
    std::string member_value_;
    uint64_t member_token_ = 0;
    uint32_t member_ttl_ms_ = 0;
    std::atomic<bool> joined_{false};
    std::thread heartbeat_thread_;

    std::string leader_key_;
    uint32_t leader_ttl_ms_ = 0;
    LeaderCb leader_cb_;
    std::atomic<bool> leader_running_{false};
    std::atomic<bool> leader_{false};
    std::thread leader_thread_;
};

}  // namespace jsfs::control
