#include "store_client.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstring>

#include "frame.h"

namespace jsfs::control {

namespace {

constexpr uint64_t kReaderPollMs = 500;

Status ConnectWithTimeout(const std::string& host, uint16_t port, uint64_t timeout_ms, int* out_fd)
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
        return Status::Error(Code::Einval, "invalid host");
    }
    const int flags = ::fcntl(fd, F_GETFL, 0);
    ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    const int rc = ::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
    if (rc != 0 && errno != EINPROGRESS) {
        ::close(fd);
        return Status::Error(Code::Eio, "connect failed");
    }
    if (rc != 0) {
        struct pollfd pfd = {};
        pfd.fd = fd;
        pfd.events = POLLOUT;
        const int ready = ::poll(&pfd, 1, static_cast<int>(timeout_ms));
        if (ready == 0) {
            ::close(fd);
            return Status::Error(Code::Etimedout, "connect timeout");
        }
        if (ready < 0) {
            ::close(fd);
            return Status::Error(Code::Eio, "connect poll failed");
        }
        int soerr = 0;
        socklen_t soerr_len = sizeof(soerr);
        if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &soerr_len) != 0 || soerr != 0) {
            ::close(fd);
            return Status::Error(Code::Eio, "connect failed");
        }
    }
    ::fcntl(fd, F_SETFL, flags);
    const int nodelay = 1;
    ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
    *out_fd = fd;
    return Status::Ok();
}

Status ParseProto(Reader* reader, uint32_t* proto)
{
    if (reader->U32(proto).IsError()) {
        return Status::Error(Code::Eio, "malformed response");
    }
    if (*proto != kProtoOk) {
        return Status::Error(static_cast<Code>(ProtoToCode(*proto)), "request rejected");
    }
    return Status::Ok();
}

}  // namespace

StoreClient::StoreClient() = default;

StoreClient::~StoreClient()
{
    Close();
}

void StoreClient::set_rpc_timeout_ms(uint64_t timeout_ms)
{
    rpc_timeout_ms_ = timeout_ms;
}

Status StoreClient::Connect(const std::string& host, uint16_t port, uint64_t timeout_ms)
{
    if (running_.load()) {
        return Status::Error(Code::Ebusy, "client already connected");
    }
    int fd = -1;
    Status s = ConnectWithTimeout(host, port, timeout_ms, &fd);
    if (s.IsError()) {
        return s;
    }
    fd_ = fd;
    running_.store(true);
    reader_thread_ = std::thread([this] { ReaderLoop(); });
    return Status::Ok();
}

void StoreClient::Close()
{
    if (!running_.exchange(false)) {
        return;
    }
    if (fd_ >= 0) {
        ::shutdown(fd_, SHUT_RDWR);
    }
    if (reader_thread_.joinable()) {
        reader_thread_.join();
    }
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
    {
        std::lock_guard<std::mutex> guard(pending_mutex_);
        for (auto& item : pending_) {
            std::lock_guard<std::mutex> pguard(item.second->mutex);
            item.second->done = true;
            item.second->cv.notify_all();
        }
        pending_.clear();
    }
    {
        std::lock_guard<std::mutex> guard(watch_mutex_);
        watches_.clear();
    }
}

void StoreClient::ReaderLoop()
{
    while (running_.load()) {
        Frame frame;
        Status s = ReadFrame(fd_, kReaderPollMs, &frame);
        if (s.IsError()) {
            if (s.code() == Code::Etimedout) {
                continue;
            }
            break;
        }
        if ((frame.flags & kFlagResponse) != 0) {
            Pending* target = nullptr;
            {
                std::lock_guard<std::mutex> guard(pending_mutex_);
                auto it = pending_.find(frame.request_id);
                if (it != pending_.end()) {
                    target = it->second;
                    pending_.erase(it);
                }
            }
            if (target == nullptr) {
                continue;
            }
            std::lock_guard<std::mutex> pguard(target->mutex);
            target->opcode = frame.opcode;
            target->payload = std::move(frame.payload);
            target->done = true;
            target->cv.notify_all();
        } else if (frame.opcode == kOpEvent) {
            Reader reader;
            reader.data = frame.payload.data();
            reader.size = frame.payload.size();
            std::string key;
            std::string value;
            if (reader.Str(&key).IsOk() && reader.Str(&value).IsOk()) {
                std::vector<WatchEntry> snapshot;
                {
                    std::lock_guard<std::mutex> guard(watch_mutex_);
                    snapshot = watches_;
                }
                for (const WatchEntry& entry : snapshot) {
                    if (key.compare(0, entry.prefix.size(), entry.prefix) == 0) {
                        entry.cb(key, value);
                    }
                }
            }
        }
    }
    {
        std::lock_guard<std::mutex> guard(pending_mutex_);
        for (auto& item : pending_) {
            std::lock_guard<std::mutex> pguard(item.second->mutex);
            item.second->done = true;
            item.second->cv.notify_all();
        }
    }
}

Status StoreClient::SendRequest(uint16_t opcode, const std::vector<uint8_t>& payload,
                                uint32_t request_id)
{
    Frame out;
    out.opcode = opcode;
    out.request_id = request_id;
    out.payload = payload;
    std::lock_guard<std::mutex> guard(write_mutex_);
    return WriteFrame(fd_, out, rpc_timeout_ms_);
}

Status StoreClient::Call(uint16_t opcode, const std::vector<uint8_t>& payload,
                         uint64_t timeout_ms, uint16_t* resp_opcode,
                         std::vector<uint8_t>* resp_payload)
{
    if (!running_.load()) {
        return Status::Error(Code::Enodev, "client not connected");
    }
    Pending pending;
    uint32_t request_id = 0;
    {
        std::lock_guard<std::mutex> guard(pending_mutex_);
        request_id = next_request_id_++;
        pending_[request_id] = &pending;
    }
    const Status send_status = SendRequest(opcode, payload, request_id);
    if (send_status.IsError()) {
        std::lock_guard<std::mutex> guard(pending_mutex_);
        pending_.erase(request_id);
        return send_status;
    }

    std::unique_lock<std::mutex> lock(pending.mutex);
    const bool done = pending.cv.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                                          [&pending] { return pending.done; });
    if (!done) {
        std::lock_guard<std::mutex> guard(pending_mutex_);
        pending_.erase(request_id);
        return Status::Error(Code::Etimedout, "rpc timeout");
    }
    if (pending.opcode == 0 && pending.payload.empty()) {
        return Status::Error(Code::Enodev, "connection closed");
    }
    *resp_opcode = pending.opcode;
    *resp_payload = std::move(pending.payload);
    return Status::Ok();
}

Status StoreClient::Ping()
{
    uint16_t resp_opcode = 0;
    std::vector<uint8_t> resp;
    Status s = Call(kOpPing, std::vector<uint8_t>(), rpc_timeout_ms_, &resp_opcode, &resp);
    if (s.IsError()) {
        return s;
    }
    Reader reader;
    reader.data = resp.data();
    reader.size = resp.size();
    uint32_t proto = 0;
    s = ParseProto(&reader, &proto);
    if (s.IsError()) {
        return s;
    }
    return Status::Ok();
}

Status StoreClient::Get(const std::string& key, std::string* value)
{
    Writer w;
    w.Str(key);
    uint16_t resp_opcode = 0;
    std::vector<uint8_t> resp;
    Status s = Call(kOpGet, w.buf, rpc_timeout_ms_, &resp_opcode, &resp);
    if (s.IsError()) {
        return s;
    }
    Reader reader;
    reader.data = resp.data();
    reader.size = resp.size();
    uint32_t proto = 0;
    std::string out;
    if (reader.U32(&proto).IsError() || reader.Str(&out).IsError()) {
        return Status::Error(Code::Eio, "malformed get response");
    }
    if (proto != kProtoOk) {
        return Status::Error(static_cast<Code>(ProtoToCode(proto)), "get failed");
    }
    *value = std::move(out);
    return Status::Ok();
}

Status StoreClient::Set(const std::string& key, const std::string& value)
{
    Writer w;
    w.Str(key);
    w.Str(value);
    uint16_t resp_opcode = 0;
    std::vector<uint8_t> resp;
    Status s = Call(kOpSet, w.buf, rpc_timeout_ms_, &resp_opcode, &resp);
    if (s.IsError()) {
        return s;
    }
    Reader reader;
    reader.data = resp.data();
    reader.size = resp.size();
    uint32_t proto = 0;
    s = ParseProto(&reader, &proto);
    if (s.IsError()) {
        if (s.code() == Code::Eio) {
            return Status::Error(Code::Eio, "malformed set response");
        }
        return s;
    }
    return Status::Ok();
}

Status StoreClient::Cas(const std::string& key, const std::string& expect,
                        const std::string& value)
{
    Writer w;
    w.Str(key);
    w.Str(expect);
    w.Str(value);
    uint16_t resp_opcode = 0;
    std::vector<uint8_t> resp;
    Status s = Call(kOpCas, w.buf, rpc_timeout_ms_, &resp_opcode, &resp);
    if (s.IsError()) {
        return s;
    }
    Reader reader;
    reader.data = resp.data();
    reader.size = resp.size();
    uint32_t proto = 0;
    s = ParseProto(&reader, &proto);
    if (s.IsError()) {
        if (s.code() == Code::Eio) {
            return Status::Error(Code::Eio, "malformed cas response");
        }
        return s;
    }
    return Status::Ok();
}

Status StoreClient::Lease(const std::string& key, uint32_t ttl_ms, uint64_t* token)
{
    return Lease(key, ttl_ms, std::string(), token);
}

Status StoreClient::Lease(const std::string& key, uint32_t ttl_ms, const std::string& value,
                          uint64_t* token)
{
    Writer w;
    w.Str(key);
    w.U32(ttl_ms);
    w.Str(value);
    uint16_t resp_opcode = 0;
    std::vector<uint8_t> resp;
    Status s = Call(kOpLease, w.buf, rpc_timeout_ms_, &resp_opcode, &resp);
    if (s.IsError()) {
        return s;
    }
    Reader reader;
    reader.data = resp.data();
    reader.size = resp.size();
    uint32_t proto = 0;
    uint64_t out = 0;
    if (reader.U32(&proto).IsError() || reader.U64(&out).IsError()) {
        return Status::Error(Code::Eio, "malformed lease response");
    }
    if (proto != kProtoOk) {
        return Status::Error(static_cast<Code>(ProtoToCode(proto)), "lease failed");
    }
    *token = out;
    return Status::Ok();
}

Status StoreClient::Renew(const std::string& key, uint64_t token, uint32_t ttl_ms)
{
    Writer w;
    w.Str(key);
    w.U64(token);
    w.U32(ttl_ms);
    uint16_t resp_opcode = 0;
    std::vector<uint8_t> resp;
    Status s = Call(kOpRenew, w.buf, rpc_timeout_ms_, &resp_opcode, &resp);
    if (s.IsError()) {
        return s;
    }
    Reader reader;
    reader.data = resp.data();
    reader.size = resp.size();
    uint32_t proto = 0;
    s = ParseProto(&reader, &proto);
    if (s.IsError()) {
        if (s.code() == Code::Eio) {
            return Status::Error(Code::Eio, "malformed renew response");
        }
        return s;
    }
    return Status::Ok();
}

Status StoreClient::Release(const std::string& key, uint64_t token)
{
    Writer w;
    w.Str(key);
    w.U64(token);
    uint16_t resp_opcode = 0;
    std::vector<uint8_t> resp;
    Status s = Call(kOpRelease, w.buf, rpc_timeout_ms_, &resp_opcode, &resp);
    if (s.IsError()) {
        return s;
    }
    Reader reader;
    reader.data = resp.data();
    reader.size = resp.size();
    uint32_t proto = 0;
    s = ParseProto(&reader, &proto);
    if (s.IsError()) {
        if (s.code() == Code::Eio) {
            return Status::Error(Code::Eio, "malformed release response");
        }
        return s;
    }
    return Status::Ok();
}

Status StoreClient::Watch(const std::string& prefix, WatchCb cb)
{
    {
        std::lock_guard<std::mutex> guard(watch_mutex_);
        for (const WatchEntry& entry : watches_) {
            if (entry.prefix == prefix) {
                return Status::Error(Code::Eexists, "prefix already watched");
            }
        }
    }
    Writer w;
    w.Str(prefix);
    uint16_t resp_opcode = 0;
    std::vector<uint8_t> resp;
    Status s = Call(kOpWatch, w.buf, rpc_timeout_ms_, &resp_opcode, &resp);
    if (s.IsError()) {
        return s;
    }
    Reader reader;
    reader.data = resp.data();
    reader.size = resp.size();
    uint32_t proto = 0;
    s = ParseProto(&reader, &proto);
    if (s.IsError()) {
        if (s.code() == Code::Eio) {
            return Status::Error(Code::Eio, "malformed watch response");
        }
        return s;
    }
    {
        std::lock_guard<std::mutex> guard(watch_mutex_);
        WatchEntry entry;
        entry.prefix = prefix;
        entry.cb = std::move(cb);
        watches_.push_back(entry);
    }
    return Status::Ok();
}

Status StoreClient::Unwatch(const std::string& prefix)
{
    Writer w;
    w.Str(prefix);
    uint16_t resp_opcode = 0;
    std::vector<uint8_t> resp;
    Status s = Call(kOpUnwatch, w.buf, rpc_timeout_ms_, &resp_opcode, &resp);
    if (s.IsError()) {
        return s;
    }
    Reader reader;
    reader.data = resp.data();
    reader.size = resp.size();
    uint32_t proto = 0;
    s = ParseProto(&reader, &proto);
    if (s.IsError()) {
        if (s.code() == Code::Eio) {
            return Status::Error(Code::Eio, "malformed unwatch response");
        }
        return s;
    }
    {
        std::lock_guard<std::mutex> guard(watch_mutex_);
        size_t kept = 0;
        for (size_t i = 0; i < watches_.size(); ++i) {
            if (watches_[i].prefix != prefix) {
                watches_[kept++] = watches_[i];
            }
        }
        watches_.resize(kept);
    }
    return Status::Ok();
}

Status StoreClient::Scan(const std::string& prefix,
                         std::vector<std::pair<std::string, std::string>>* out)
{
    Writer w;
    w.Str(prefix);
    uint16_t resp_opcode = 0;
    std::vector<uint8_t> resp;
    Status s = Call(kOpScan, w.buf, rpc_timeout_ms_, &resp_opcode, &resp);
    if (s.IsError()) {
        return s;
    }
    Reader reader;
    reader.data = resp.data();
    reader.size = resp.size();
    uint32_t proto = 0;
    uint32_t count = 0;
    if (reader.U32(&proto).IsError() || reader.U32(&count).IsError()) {
        return Status::Error(Code::Eio, "malformed scan response");
    }
    if (proto != kProtoOk) {
        return Status::Error(static_cast<Code>(ProtoToCode(proto)), "scan failed");
    }
    for (uint32_t i = 0; i < count; ++i) {
        std::string key;
        std::string value;
        if (reader.Str(&key).IsError() || reader.Str(&value).IsError()) {
            return Status::Error(Code::Eio, "malformed scan response");
        }
        out->emplace_back(std::move(key), std::move(value));
    }
    return Status::Ok();
}

}  // namespace jsfs::control