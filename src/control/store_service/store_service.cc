#include "store_service.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <cstring>

#include "frame.h"

namespace jsfs::control {

namespace {

constexpr uint64_t kSweepIntervalMs = 100;
constexpr uint64_t kIoTimeoutMs = 5000;

uint64_t NowMs()
{
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
}

}  // namespace

StoreService::StoreService() = default;

StoreService::~StoreService()
{
    Stop();
}

uint16_t StoreService::port() const
{
    return port_;
}

Status StoreService::Start(const std::string& host, uint16_t port)
{
    if (running_.load()) {
        return Status::Error(Code::Ebusy, "service already running");
    }
    listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd_ < 0) {
        return Status::Error(Code::Eio, "socket failed");
    }
    const int reuse = 1;
    ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (host.empty() || host == "0.0.0.0") {
        addr.sin_addr.s_addr = INADDR_ANY;
    } else if (::inet_pton(AF_INET, host.c_str(), &addr.sin_addr) != 1) {
        ::close(listen_fd_);
        listen_fd_ = -1;
        return Status::Error(Code::Einval, "invalid bind host");
    }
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
        port_ = port;
    }

    running_.store(true);
    accept_thread_ = std::thread([this] { AcceptLoop(); });
    sweep_thread_ = std::thread([this] { SweepLoop(); });
    return Status::Ok();
}

void StoreService::Stop()
{
    if (!running_.exchange(false)) {
        return;
    }
    if (listen_fd_ >= 0) {
        ::shutdown(listen_fd_, SHUT_RDWR);
        ::close(listen_fd_);
        listen_fd_ = -1;
    }
    {
        std::lock_guard<std::mutex> guard(conn_mutex_);
        for (const int fd : conns_) {
            ::shutdown(fd, SHUT_RDWR);
        }
    }
    if (accept_thread_.joinable()) {
        accept_thread_.join();
    }
    if (sweep_thread_.joinable()) {
        sweep_thread_.join();
    }
    std::lock_guard<std::mutex> guard(mutex_);
    watchers_.clear();
}

void StoreService::AcceptLoop()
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
        std::thread([this, fd] { ServeConnection(fd); }).detach();
    }
}

void StoreService::ServeConnection(int fd)
{
    {
        std::lock_guard<std::mutex> guard(conn_mutex_);
        conns_.push_back(fd);
    }
    while (running_.load()) {
        Frame request;
        Status s = ReadFrame(fd, kIoTimeoutMs, &request);
        if (s.IsError()) {
            if (s.code() == Code::Etimedout) {
                continue;
            }
            break;
        }
        Frame response;
        response.flags = kFlagResponse;
        response.request_id = request.request_id;
        response.opcode = request.opcode;

        Reader reader;
        reader.data = request.payload.data();
        reader.size = request.payload.size();
        const uint64_t now = NowMs();

        switch (request.opcode) {
            case kOpPing: {
                Writer w;
                w.U32(0);
                response.payload = w.buf;
                break;
            }
            case kOpGet: {
                std::string key;
                std::string value;
                uint32_t proto = 3;
                if (reader.Str(&key).IsOk()) {
                    std::lock_guard<std::mutex> guard(mutex_);
                    proto = kv_.Get(key, now, &value);
                }
                Writer w;
                w.U32(proto);
                w.Str(value);
                response.payload = w.buf;
                break;
            }
            case kOpSet: {
                std::string key;
                std::string value;
                uint32_t proto = 3;
                if (reader.Str(&key).IsOk() && reader.Str(&value).IsOk()) {
                    {
                        std::lock_guard<std::mutex> guard(mutex_);
                        proto = kv_.Set(key, value);
                    }
                    if (proto == 0) {
                        NotifyWatchers(key, value);
                    }
                }
                Writer w;
                w.U32(proto);
                response.payload = w.buf;
                break;
            }
            case kOpCas: {
                std::string key;
                std::string expect;
                std::string value;
                uint32_t proto = 3;
                if (reader.Str(&key).IsOk() && reader.Str(&expect).IsOk() &&
                    reader.Str(&value).IsOk()) {
                    {
                        std::lock_guard<std::mutex> guard(mutex_);
                        proto = kv_.Cas(key, expect, value, now);
                    }
                    if (proto == 0) {
                        NotifyWatchers(key, value);
                    }
                }
                Writer w;
                w.U32(proto);
                response.payload = w.buf;
                break;
            }
            case kOpLease: {
                std::string key;
                uint32_t ttl_ms = 0;
                uint32_t proto = 3;
                uint64_t token = 0;
                if (reader.Str(&key).IsOk() && reader.U32(&ttl_ms).IsOk()) {
                    std::string value;
                    (void)reader.Str(&value);
                    std::lock_guard<std::mutex> guard(mutex_);
                    proto = kv_.Lease(key, ttl_ms, now, value, &token);
                }
                Writer w;
                w.U32(proto);
                w.U64(token);
                response.payload = w.buf;
                break;
            }
            case kOpRenew: {
                std::string key;
                uint64_t token = 0;
                uint32_t ttl_ms = 0;
                uint32_t proto = 3;
                if (reader.Str(&key).IsOk() && reader.U64(&token).IsOk() &&
                    reader.U32(&ttl_ms).IsOk()) {
                    std::lock_guard<std::mutex> guard(mutex_);
                    proto = kv_.Renew(key, token, ttl_ms, now);
                }
                Writer w;
                w.U32(proto);
                response.payload = w.buf;
                break;
            }
            case kOpRelease: {
                std::string key;
                uint64_t token = 0;
                uint32_t proto = 3;
                if (reader.Str(&key).IsOk() && reader.U64(&token).IsOk()) {
                    {
                        std::lock_guard<std::mutex> guard(mutex_);
                        proto = kv_.Release(key, token, now);
                    }
                    if (proto == 0) {
                        NotifyWatchers(key, std::string());
                    }
                }
                Writer w;
                w.U32(proto);
                response.payload = w.buf;
                break;
            }
            case kOpWatch: {
                std::string prefix;
                uint32_t proto = 3;
                if (reader.Str(&prefix).IsOk()) {
                    std::lock_guard<std::mutex> guard(mutex_);
                    Watcher watcher;
                    watcher.fd = fd;
                    watcher.prefix = prefix;
                    watchers_.push_back(watcher);
                    proto = 0;
                }
                Writer w;
                w.U32(proto);
                response.payload = w.buf;
                break;
            }
            case kOpUnwatch: {
                std::string prefix;
                uint32_t proto = 3;
                if (reader.Str(&prefix).IsOk()) {
                    std::lock_guard<std::mutex> guard(mutex_);
                    size_t kept = 0;
                    for (size_t i = 0; i < watchers_.size(); ++i) {
                        if (!(watchers_[i].fd == fd && watchers_[i].prefix == prefix)) {
                            watchers_[kept++] = watchers_[i];
                        }
                    }
                    watchers_.resize(kept);
                    proto = 0;
                }
                Writer w;
                w.U32(proto);
                response.payload = w.buf;
                break;
            }
            case kOpScan: {
                std::string prefix;
                uint32_t proto = 3;
                std::vector<std::pair<std::string, std::string>> items;
                if (reader.Str(&prefix).IsOk()) {
                    std::lock_guard<std::mutex> guard(mutex_);
                    proto = kv_.Scan(prefix, now, &items);
                }
                Writer w;
                w.U32(proto);
                w.U32(static_cast<uint32_t>(items.size()));
                for (const auto& item : items) {
                    w.Str(item.first);
                    w.Str(item.second);
                }
                response.payload = w.buf;
                break;
            }
            default: {
                Writer w;
                w.U32(3);
                response.payload = w.buf;
                break;
            }
        }
        {
            std::lock_guard<std::mutex> write_guard(write_mutex_);
            if (WriteFrame(fd, response, kIoTimeoutMs).IsError()) {
                break;
            }
        }
    }
    {
        std::lock_guard<std::mutex> guard(mutex_);
        size_t kept = 0;
        for (size_t i = 0; i < watchers_.size(); ++i) {
            if (watchers_[i].fd != fd) {
                watchers_[kept++] = watchers_[i];
            }
        }
        watchers_.resize(kept);
    }
    {
        std::lock_guard<std::mutex> guard(conn_mutex_);
        size_t kept = 0;
        for (size_t i = 0; i < conns_.size(); ++i) {
            if (conns_[i] != fd) {
                conns_[kept++] = conns_[i];
            }
        }
        conns_.resize(kept);
    }
    ::close(fd);
}

void StoreService::SweepLoop()
{
    while (running_.load()) {
        std::vector<std::pair<std::string, std::string>> expired;
        {
            std::lock_guard<std::mutex> guard(mutex_);
            kv_.Sweep(NowMs(), &expired);
        }
        for (const auto& item : expired) {
            NotifyWatchers(item.first, item.second);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(kSweepIntervalMs));
    }
}

void StoreService::NotifyWatchers(const std::string& key, const std::string& value)
{
    std::lock_guard<std::mutex> guard(mutex_);
    for (const Watcher& watcher : watchers_) {
        if (key.compare(0, watcher.prefix.size(), watcher.prefix) != 0) {
            continue;
        }
        Frame event;
        event.opcode = kOpEvent;
        Writer w;
        w.Str(key);
        w.Str(value);
        event.payload = w.buf;
        std::lock_guard<std::mutex> write_guard(write_mutex_);
        (void)WriteFrame(watcher.fd, event, 100);
    }
}

}  // namespace jsfs::control
