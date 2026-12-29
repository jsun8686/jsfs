#include "cluster.h"

#include <chrono>

namespace jsfs::control {

namespace {

bool ParseMemberKey(const std::string& key, const std::string& fsid, uint32_t* rank)
{
    const std::string prefix = "member:" + fsid + ":";
    if (key.compare(0, prefix.size(), prefix) != 0) {
        return false;
    }
    const std::string tail = key.substr(prefix.size());
    if (tail.empty()) {
        return false;
    }
    for (const char c : tail) {
        if (c < '0' || c > '9') {
            return false;
        }
    }
    uint64_t value = 0;
    for (const char c : tail) {
        value = value * 10 + static_cast<uint64_t>(c - '0');
        if (value > 0xFFFFFFFFull) {
            return false;
        }
    }
    *rank = static_cast<uint32_t>(value);
    return true;
}

}  // namespace

ClusterManager::ClusterManager(StoreClient* store) : store_(store) {}

ClusterManager::~ClusterManager()
{
    Leave();
    StopLeader();
}

Status ClusterManager::Join(const std::string& fsid, uint32_t rank, const std::string& endpoint,
                            uint32_t ttl_ms)
{
    if (joined_.exchange(true)) {
        return Status::Error(Code::Ebusy, "already joined");
    }
    member_key_ = "member:" + fsid + ":" + std::to_string(rank);
    member_value_ = endpoint;
    member_ttl_ms_ = ttl_ms;
    uint64_t token = 0;
    Status s = store_->Lease(member_key_, ttl_ms, endpoint, &token);
    if (s.IsError()) {
        joined_.store(false);
        return s;
    }
    member_token_ = token;
    heartbeat_thread_ = std::thread([this] { HeartbeatLoop(); });
    return Status::Ok();
}

Status ClusterManager::Leave()
{
    if (!joined_.exchange(false)) {
        return Status::Ok();
    }
    if (heartbeat_thread_.joinable()) {
        heartbeat_thread_.join();
    }
    const Status s = store_->Release(member_key_, member_token_);
    member_token_ = 0;
    return s;
}

Status ClusterManager::Members(const std::string& fsid, std::vector<MemberInfo>* out)
{
    std::vector<std::pair<std::string, std::string>> items;
    Status s = store_->Scan("member:" + fsid + ":", &items);
    if (s.IsError()) {
        return s;
    }
    for (const auto& item : items) {
        MemberInfo info;
        info.fsid = fsid;
        info.endpoint = item.second;
        if (!ParseMemberKey(item.first, fsid, &info.rank)) {
            continue;
        }
        out->push_back(info);
    }
    return Status::Ok();
}

void ClusterManager::HeartbeatLoop()
{
    const uint32_t interval = member_ttl_ms_ / 3 == 0 ? 1 : member_ttl_ms_ / 3;
    while (joined_.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(interval));
        if (!joined_.load()) {
            break;
        }
        const Status s = store_->Renew(member_key_, member_token_, member_ttl_ms_);
        if (s.IsError()) {
            break;
        }
    }
}

Status ClusterManager::ElectLeader(const std::string& fsid, const std::string& scope,
                                   uint32_t ttl_ms, LeaderCb cb)
{
    if (leader_running_.exchange(true)) {
        return Status::Error(Code::Ebusy, "leader election already running");
    }
    leader_key_ = "leader:" + fsid + ":" + scope;
    leader_ttl_ms_ = ttl_ms;
    leader_cb_ = std::move(cb);
    leader_.store(false);
    leader_thread_ = std::thread([this] { LeaderLoop(); });
    return Status::Ok();
}

void ClusterManager::StopLeader()
{
    if (!leader_running_.exchange(false)) {
        return;
    }
    if (leader_thread_.joinable()) {
        leader_thread_.join();
    }
    leader_cb_ = nullptr;
}

bool ClusterManager::IsLeader() const
{
    return leader_.load();
}

void ClusterManager::LeaderLoop()
{
    const uint32_t renew_interval = leader_ttl_ms_ / 2 == 0 ? 1 : leader_ttl_ms_ / 2;
    uint64_t token = 0;
    while (leader_running_.load()) {
        if (token == 0) {
            const Status s = store_->Lease(leader_key_, leader_ttl_ms_, &token);
            if (s.IsError()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(renew_interval));
                continue;
            }
            leader_.store(true);
            if (leader_cb_ != nullptr) {
                leader_cb_(true);
            }
        } else {
            const Status s = store_->Renew(leader_key_, token, leader_ttl_ms_);
            if (s.IsError()) {
                token = 0;
                if (leader_.exchange(false)) {
                    if (leader_cb_ != nullptr) {
                        leader_cb_(false);
                    }
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(renew_interval));
                continue;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(renew_interval));
        }
    }
    if (leader_.exchange(false)) {
        if (leader_cb_ != nullptr) {
            leader_cb_(false);
        }
    }
    if (token != 0) {
        (void)store_->Release(leader_key_, token);
    }
}

}  // namespace jsfs::control
