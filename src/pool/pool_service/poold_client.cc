#include "poold_client.h"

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
#include <vector>

#include "frame.h"
#include "log.h"
#include "pool_protocol.h"

namespace jsfs::pool {

namespace {

constexpr uint64_t kRpcTimeoutMs = 60000;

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

Status ProtoToStatus(uint32_t proto, const char* context)
{
    switch (proto) {
        case proto::kOk:
            return Status::Ok();
        case proto::kExists:
            return Status::Error(Code::Eexists, context);
        case proto::kNoent:
            return Status::Error(Code::Enoent, context);
        case proto::kBusy:
            return Status::Error(Code::Ebusy, context);
        case proto::kStale:
            return Status::Error(Code::Estale, context);
        case proto::kNospc:
            return Status::Error(Code::Enospc, context);
        case proto::kInval:
            return Status::Error(Code::Einval, context);
        case proto::kError:
        default:
            return Status::Error(Code::Eio, context);
    }
}

}  // namespace

PooldClient::PooldClient() = default;

PooldClient::~PooldClient()
{
    Close();
}

uint64_t PooldClient::session_id() const
{
    return session_id_;
}

uint32_t PooldClient::rank() const
{
    return rank_;
}

uint32_t PooldClient::world() const
{
    return world_;
}

uint64_t PooldClient::max_dram() const
{
    return max_dram_;
}

uint64_t PooldClient::max_hbm() const
{
    return max_hbm_;
}

Status PooldClient::Connect(const std::string& host, uint16_t port)
{
    if (running_.load()) {
        return Status::Error(Code::Ebusy, "client already connected");
    }
    int fd = -1;
    Status s = ConnectWithTimeout(host, port, kRpcTimeoutMs, &fd);
    if (s.IsError()) {
        return s;
    }
    fd_ = fd;
    running_.store(true);
    return Status::Ok();
}

void PooldClient::Close()
{
    if (!running_.exchange(false)) {
        return;
    }
    if (fd_ >= 0) {
        ::shutdown(fd_, SHUT_RDWR);
    }
    if (renew_thread_.joinable()) {
        renew_thread_.join();
    }
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
    session_id_ = 0;
}

Status PooldClient::Call(uint16_t opcode, const std::vector<uint8_t>& payload,
                         uint16_t* resp_opcode, std::vector<uint8_t>* resp_payload)
{
    if (!running_.load()) {
        return Status::Error(Code::Enodev, "poold client not connected");
    }
    control::Frame request;
    request.opcode = opcode;
    {
        std::lock_guard<std::mutex> guard(rpc_mutex_);
        request.request_id = next_request_id_++;
        request.payload = payload;
        const std::vector<uint8_t> raw = control::EncodeFrame(request);
        size_t done = 0;
        while (done < raw.size()) {
            const ssize_t n = ::send(fd_, raw.data() + done, raw.size() - done, MSG_NOSIGNAL);
            if (n < 0) {
                if (errno == EINTR) {
                    continue;
                }
                JSFS_LOG_ERROR("poold", "call send failed opcode=%u fd=%d errno=%d sent=%llu/%llu",
                               request.opcode, fd_, errno,
                               static_cast<unsigned long long>(done),
                               static_cast<unsigned long long>(raw.size()));
                return Status::Error(Code::Eio, "poold send failed");
            }
            done += static_cast<size_t>(n);
        }

        control::Frame response;
        Status s = control::ReadFrame(fd_, kRpcTimeoutMs, &response);
        if (s.IsError()) {
            return s;
        }
        if ((response.flags & control::kFlagResponse) == 0 ||
            response.request_id != request.request_id) {
            return Status::Error(Code::Eio, "poold response mismatch");
        }
        *resp_opcode = response.opcode;
        *resp_payload = std::move(response.payload);
    }
    return Status::Ok();
}

Status PooldClient::Create(uint64_t fsid, uint32_t world, uint64_t max_dram, uint64_t max_hbm)
{
    control::Writer w;
    w.U64(fsid);
    w.U32(world);
    w.U64(max_dram);
    w.U64(max_hbm);
    uint16_t resp_opcode = 0;
    std::vector<uint8_t> resp;
    Status s = Call(control::kOpPoolCreate, w.buf, &resp_opcode, &resp);
    if (s.IsError()) {
        return s;
    }
    control::Reader reader;
    reader.data = resp.data();
    reader.size = resp.size();
    uint32_t proto = control::kProtoError;
    if (reader.U32(&proto).IsError()) {
        return Status::Error(Code::Eio, "malformed create response");
    }
    return ProtoToStatus(proto, "pool create failed");
}

Status PooldClient::Join(uint64_t fsid, uint32_t requested_rank, uint32_t ttl_ms)
{
    control::Writer w;
    w.U64(fsid);
    w.U32(requested_rank == static_cast<uint32_t>(-1) ? 0xFFFFFFFFu : requested_rank);
    w.U32(ttl_ms);
    uint16_t resp_opcode = 0;
    std::vector<uint8_t> resp;
    Status s = Call(control::kOpPoolJoin, w.buf, &resp_opcode, &resp);
    if (s.IsError()) {
        return s;
    }
    control::Reader reader;
    reader.data = resp.data();
    reader.size = resp.size();
    uint32_t proto = control::kProtoError;
    if (reader.U32(&proto).IsError()) {
        return Status::Error(Code::Eio, "malformed join response");
    }
    s = ProtoToStatus(proto, "pool join failed");
    if (s.IsError()) {
        return s;
    }
    uint64_t session_id = 0;
    uint32_t rank = 0;
    uint32_t world = 0;
    uint64_t dram = 0;
    uint64_t hbm = 0;
    if (reader.U64(&session_id).IsError() || reader.U32(&rank).IsError() ||
        reader.U32(&world).IsError() || reader.U64(&dram).IsError() ||
        reader.U64(&hbm).IsError()) {
        return Status::Error(Code::Eio, "malformed join response");
    }
    session_id_ = session_id;
    rank_ = rank;
    world_ = world;
    max_dram_ = dram;
    max_hbm_ = hbm;
    ttl_ms_ = ttl_ms;
    renew_thread_ = std::thread([this] { RenewLoop(); });
    return Status::Ok();
}

Status PooldClient::Leave()
{
    if (session_id_ == 0) {
        return Status::Ok();
    }
    control::Writer w;
    w.U64(session_id_);
    uint16_t resp_opcode = 0;
    std::vector<uint8_t> resp;
    Status s = Call(control::kOpPoolLeave, w.buf, &resp_opcode, &resp);
    session_id_ = 0;
    if (s.IsError()) {
        return s;
    }
    control::Reader reader;
    reader.data = resp.data();
    reader.size = resp.size();
    uint32_t proto = control::kProtoError;
    if (reader.U32(&proto).IsError()) {
        return Status::Error(Code::Eio, "malformed leave response");
    }
    return ProtoToStatus(proto, "pool leave failed");
}

Status PooldClient::Alloc(Media media, uint64_t size, GvaInfo* out)
{
    if (session_id_ == 0) {
        return Status::Error(Code::Enodev, "pool session not joined");
    }
    if (out == nullptr || size == 0 || size % (2ull * 1024 * 1024) != 0) {
        return Status::Error(Code::Einval, "size must be non-zero 2M aligned");
    }
    control::Writer w;
    w.U64(session_id_);
    w.U32(media == Media::DEVICE ? proto::kMediaDevice : proto::kMediaHost);
    w.U64(size);
    uint16_t resp_opcode = 0;
    std::vector<uint8_t> resp;
    Status s = Call(control::kOpPoolAlloc, w.buf, &resp_opcode, &resp);
    if (s.IsError()) {
        return s;
    }
    control::Reader reader;
    reader.data = resp.data();
    reader.size = resp.size();
    uint32_t proto = control::kProtoError;
    if (reader.U32(&proto).IsError()) {
        return Status::Error(Code::Eio, "malformed alloc response");
    }
    s = ProtoToStatus(proto, "pool alloc failed");
    if (s.IsError()) {
        return s;
    }
    uint64_t gva = 0;
    uint32_t rank = 0;
    uint64_t out_size = 0;
    if (reader.U64(&gva).IsError() || reader.U32(&rank).IsError() ||
        reader.U64(&out_size).IsError()) {
        return Status::Error(Code::Eio, "malformed alloc response");
    }
    out->gva = Gva::From(gva);
    out->owner_rank = rank;
    out->size = out_size;
    return Status::Ok();
}

Status PooldClient::ReadRange(Gva gva, void* out, uint64_t size)
{
    if (session_id_ == 0) {
        return Status::Error(Code::Enodev, "pool session not joined");
    }
    if (out == nullptr || size == 0) {
        return Status::Error(Code::Einval, "invalid read range");
    }
    control::Writer w;
    w.U64(session_id_);
    w.U64(gva.Value());
    w.U64(size);
    uint16_t resp_opcode = 0;
    std::vector<uint8_t> resp;
    Status s = Call(control::kOpPoolRead, w.buf, &resp_opcode, &resp);
    if (s.IsError()) {
        return s;
    }
    control::Reader reader;
    reader.data = resp.data();
    reader.size = resp.size();
    uint32_t proto = control::kProtoError;
    if (reader.U32(&proto).IsError()) {
        return Status::Error(Code::Eio, "malformed read response");
    }
    s = ProtoToStatus(proto, "pool read failed");
    if (s.IsError()) {
        return s;
    }
    if (reader.size - reader.pos < size) {
        return Status::Error(Code::Eio, "pool read response truncated");
    }
    std::memcpy(out, reader.data + reader.pos, static_cast<size_t>(size));
    return Status::Ok();
}

Status PooldClient::WriteRange(Gva gva, const void* data, uint64_t size)
{
    if (session_id_ == 0) {
        return Status::Error(Code::Enodev, "pool session not joined");
    }
    if (data == nullptr || size == 0) {
        return Status::Error(Code::Einval, "invalid write range");
    }
    control::Writer w;
    w.U64(session_id_);
    w.U64(gva.Value());
    w.U64(size);
    w.Buf(static_cast<const uint8_t*>(data), static_cast<size_t>(size));
    uint16_t resp_opcode = 0;
    std::vector<uint8_t> resp;
    Status s = Call(control::kOpPoolWrite, w.buf, &resp_opcode, &resp);
    if (s.IsError()) {
        return s;
    }
    control::Reader reader;
    reader.data = resp.data();
    reader.size = resp.size();
    uint32_t proto = control::kProtoError;
    if (reader.U32(&proto).IsError()) {
        return Status::Error(Code::Eio, "malformed write response");
    }
    return ProtoToStatus(proto, "pool write failed");
}

Status PooldClient::Link(uint32_t device_id, const std::vector<uint8_t>& eid,
                         uint32_t* far_device_out, std::vector<uint8_t>* desc_out)
{
    if (session_id_ == 0) {
        return Status::Error(Code::Enodev, "pool session not joined");
    }
    if (far_device_out == nullptr || desc_out == nullptr || eid.size() != 16) {
        return Status::Error(Code::Einval, "invalid link args");
    }
    control::Writer w;
    w.U64(session_id_);
    w.U32(rank_);
    w.U32(device_id);
    w.Buf(eid.data(), eid.size());
    uint16_t resp_opcode = 0;
    std::vector<uint8_t> resp;
    Status s = Call(control::kOpPoolLink, w.buf, &resp_opcode, &resp);
    if (s.IsError()) {
        return s;
    }
    control::Reader reader;
    reader.data = resp.data();
    reader.size = resp.size();
    uint32_t proto = control::kProtoError;
    if (reader.U32(&proto).IsError()) {
        return Status::Error(Code::Eio, "malformed link response");
    }
    s = ProtoToStatus(proto, "pool link failed");
    if (s.IsError()) {
        return s;
    }
    uint32_t far_device = 0;
    uint32_t desc_len = 0;
    if (reader.U32(&far_device).IsError() || reader.U32(&desc_len).IsError() ||
        reader.size - reader.pos < desc_len) {
        return Status::Error(Code::Eio, "malformed link response");
    }
    *far_device_out = far_device;
    desc_out->assign(reader.data + reader.pos, reader.data + reader.pos + desc_len);
    return Status::Ok();
}

void PooldClient::RenewLoop(){
    const uint32_t interval = ttl_ms_ / 3 == 0 ? 1 : ttl_ms_ / 3;
    while (running_.load()) {
        for (uint32_t waited = 0; waited < interval && running_.load(); waited += 20) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        if (!running_.load() || session_id_ == 0) {
            break;
        }
        control::Writer w;
        w.U64(session_id_);
        w.U32(ttl_ms_);
        uint16_t resp_opcode = 0;
        std::vector<uint8_t> resp;
        const Status s = Call(control::kOpPoolRenew, w.buf, &resp_opcode, &resp);
        if (s.IsError()) {
            break;
        }
        control::Reader reader;
        reader.data = resp.data();
        reader.size = resp.size();
        uint32_t proto = control::kProtoError;
        if (reader.U32(&proto).IsError() || proto != proto::kOk) {
            break;
        }
    }
}

}  // namespace jsfs::pool
