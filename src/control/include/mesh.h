#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "status.h"

namespace jsfs::control {

class MeshNode {
public:
    using SubCb = std::function<void(const std::string& key, const std::string& value)>;

    MeshNode();
    ~MeshNode();

    Status Start(uint16_t listen_port);
    void Stop();

    Status ConnectPeer(const std::string& host, uint16_t port);
    Status Publish(const std::string& key, const std::string& value);
    Status Subscribe(const std::string& prefix, SubCb cb);
    Status Unsubscribe(const std::string& prefix);

    uint16_t port() const;

private:
    struct Peer {
        int fd = -1;
    };

    void AcceptLoop();
    void PeerLoop(int fd);
    void RemovePeer(int fd);
    void Dispatch(const std::string& key, const std::string& value);

    int listen_fd_ = -1;
    uint16_t port_ = 0;
    std::atomic<bool> running_{false};
    std::thread accept_thread_;

    std::mutex peer_mutex_;
    std::vector<Peer> peers_;
    std::mutex write_mutex_;

    struct SubEntry {
        std::string prefix;
        SubCb cb;
    };
    std::mutex sub_mutex_;
    std::vector<SubEntry> subs_;
};

}  // namespace jsfs::control
