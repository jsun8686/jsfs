#include "mesh.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include "frame.h"

namespace jsfs::control {

namespace {

constexpr uint64_t kIoTimeoutMs = 500;
constexpr uint64_t kPublishTimeoutMs = 1000;

Status ConnectPeerFd(const std::string& host, uint16_t port, int* out_fd)
{
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return Status::Error(Code::Eio, "socket failed");
    }
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (::inet_pton(AF_INET, host.c_str(), &addr.sin_addr) != 1) {
        ::close(fd);
        return Status::Error(Code::Einval, "invalid peer host");
    }
    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(fd);
        return Status::Error(Code::Eio, "connect failed");
    }
    const int nodelay = 1;
    ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
    *out_fd = fd;
    return Status::Ok();
}

}  // namespace

MeshNode::MeshNode() = default;

MeshNode::~MeshNode()
{
    Stop();
}

uint16_t MeshNode::port() const
{
    return port_;
}

Status MeshNode::Start(uint16_t listen_port)
{
    if (running_.load()) {
        return Status::Error(Code::Ebusy, "mesh already running");
    }
    listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd_ < 0) {
        return Status::Error(Code::Eio, "socket failed");
    }
    const int reuse = 1;
    ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(listen_port);
    addr.sin_addr.s_addr = INADDR_ANY;
    if (::bind(listen_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(listen_fd_);
        listen_fd_ = -1;
        return Status::Error(Code::Eio, "bind failed");
    }
    if (::listen(listen_fd_, 64) != 0) {
        ::close(listen_fd_);
        listen_fd_ = -1;
        return Status::Error(Code::Eio, "listen failed");
    }
    sockaddr_in bound{};
    socklen_t bound_len = sizeof(bound);
    if (::getsockname(listen_fd_, reinterpret_cast<sockaddr*>(&bound), &bound_len) == 0) {
        port_ = ntohs(bound.sin_port);
    } else {
        port_ = listen_port;
    }

    running_.store(true);
    accept_thread_ = std::thread([this] { AcceptLoop(); });
    return Status::Ok();
}

void MeshNode::Stop()
{
    if (!running_.exchange(false)) {
        return;
    }
    if (listen_fd_ >= 0) {
        ::shutdown(listen_fd_, SHUT_RDWR);
        ::close(listen_fd_);
        listen_fd_ = -1;
    }
    if (accept_thread_.joinable()) {
        accept_thread_.join();
    }
    std::vector<Peer> snapshot;
    {
        std::lock_guard<std::mutex> guard(peer_mutex_);
        snapshot = peers_;
        peers_.clear();
    }
    for (const Peer& peer : snapshot) {
        ::shutdown(peer.fd, SHUT_RDWR);
        ::close(peer.fd);
    }
    {
        std::lock_guard<std::mutex> guard(sub_mutex_);
        subs_.clear();
    }
}

void MeshNode::AcceptLoop()
{
    while (running_.load()) {
        const int fd = ::accept(listen_fd_, nullptr, nullptr);
        if (fd < 0) {
            if (!running_.load()) {
                break;
            }
            continue;
        }
        const int nodelay = 1;
        ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
        {
            std::lock_guard<std::mutex> guard(peer_mutex_);
            Peer peer;
            peer.fd = fd;
            peers_.push_back(peer);
        }
        std::thread([this, fd] { PeerLoop(fd); }).detach();
    }
}

Status MeshNode::ConnectPeer(const std::string& host, uint16_t port)
{
    if (!running_.load()) {
        return Status::Error(Code::Enodev, "mesh not running");
    }
    int fd = -1;
    Status s = ConnectPeerFd(host, port, &fd);
    if (s.IsError()) {
        return s;
    }
    {
        std::lock_guard<std::mutex> guard(peer_mutex_);
        Peer peer;
        peer.fd = fd;
        peers_.push_back(peer);
    }
    std::thread([this, fd] { PeerLoop(fd); }).detach();
    return Status::Ok();
}

void MeshNode::PeerLoop(int fd)
{
    while (running_.load()) {
        Frame frame;
        Status s = ReadFrame(fd, kIoTimeoutMs, &frame);
        if (s.IsError()) {
            if (s.code() == Code::Etimedout) {
                continue;
            }
            break;
        }
        if (frame.opcode == kOpMeshMsg) {
            Reader reader;
            reader.data = frame.payload.data();
            reader.size = frame.payload.size();
            std::string key;
            std::string value;
            if (reader.Str(&key).IsOk() && reader.Str(&value).IsOk()) {
                Dispatch(key, value);
            }
        }
    }
    RemovePeer(fd);
}

void MeshNode::RemovePeer(int fd)
{
    bool removed = false;
    {
        std::lock_guard<std::mutex> guard(peer_mutex_);
        size_t kept = 0;
        for (size_t i = 0; i < peers_.size(); ++i) {
            if (peers_[i].fd != fd) {
                peers_[kept++] = peers_[i];
            } else {
                removed = true;
            }
        }
        peers_.resize(kept);
    }
    if (removed) {
        ::close(fd);
    }
}

Status MeshNode::Publish(const std::string& key, const std::string& value)
{
    if (!running_.load()) {
        return Status::Error(Code::Enodev, "mesh not running");
    }
    Writer w;
    w.Str(key);
    w.Str(value);
    Frame frame;
    frame.opcode = kOpMeshMsg;
    frame.payload = w.buf;

    std::vector<Peer> snapshot;
    {
        std::lock_guard<std::mutex> guard(peer_mutex_);
        snapshot = peers_;
    }
    size_t delivered = 0;
    {
        std::lock_guard<std::mutex> guard(write_mutex_);
        for (const Peer& peer : snapshot) {
            if (WriteFrame(peer.fd, frame, kPublishTimeoutMs).IsOk()) {
                delivered += 1;
            }
        }
    }
    if (delivered == 0 && !snapshot.empty()) {
        return Status::Error(Code::Eio, "no peer reachable");
    }
    return Status::Ok();
}

Status MeshNode::Subscribe(const std::string& prefix, SubCb cb)
{
    std::lock_guard<std::mutex> guard(sub_mutex_);
    for (const SubEntry& entry : subs_) {
        if (entry.prefix == prefix) {
            return Status::Error(Code::Eexists, "prefix already subscribed");
        }
    }
    SubEntry entry;
    entry.prefix = prefix;
    entry.cb = std::move(cb);
    subs_.push_back(entry);
    return Status::Ok();
}

Status MeshNode::Unsubscribe(const std::string& prefix)
{
    std::lock_guard<std::mutex> guard(sub_mutex_);
    size_t kept = 0;
    for (size_t i = 0; i < subs_.size(); ++i) {
        if (subs_[i].prefix != prefix) {
            subs_[kept++] = subs_[i];
        }
    }
    subs_.resize(kept);
    return Status::Ok();
}

void MeshNode::Dispatch(const std::string& key, const std::string& value)
{
    std::vector<SubEntry> snapshot;
    {
        std::lock_guard<std::mutex> guard(sub_mutex_);
        snapshot = subs_;
    }
    for (const SubEntry& entry : snapshot) {
        if (key.compare(0, entry.prefix.size(), entry.prefix) == 0) {
            entry.cb(key, value);
        }
    }
}

}  // namespace jsfs::control
