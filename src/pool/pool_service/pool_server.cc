#include "pool_server.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <cstring>

#include "frame.h"
#include "pool_protocol.h"

namespace jsfs::pool {

namespace {

constexpr uint64_t kSweepIntervalMs = 100;
constexpr uint64_t kIoTimeoutMs = 60000;
constexpr uint64_t kHostGvaBase = 0x280000000000ull;
constexpr uint64_t kDeviceGvaBase = 0x100000000000ull;
constexpr uint64_t k2M = 2ull * 1024ull * 1024ull;
constexpr uint32_t kEidWireLen = 32;

uint64_t NowMs()
{
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
}

struct FarSegment {
    void* base = nullptr;
    uint64_t size = 0;

    FarSegment() = default;
    FarSegment(const FarSegment&) = delete;
    FarSegment& operator=(const FarSegment&) = delete;

    ~FarSegment()
    {
        if (base != nullptr) {
            ::munmap(base, static_cast<size_t>(size));
        }
    }

    bool Init(uint64_t bytes)
    {
        void* p = ::mmap(nullptr, static_cast<size_t>(bytes), PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (p == MAP_FAILED) {
            return false;
        }
        base = p;
        size = bytes;
        return true;
    }
};

struct PoolState {
    uint64_t fsid = 0;
    uint32_t world = 0;
    uint64_t max_dram = 0;
    uint64_t max_hbm = 0;
    std::vector<uint64_t> host_used;
    std::vector<uint64_t> device_used;
    std::vector<uint64_t> rank_owner;
    FarSegment host_seg;
    FarSegment device_seg;
    std::vector<uint8_t> far_desc;

    PoolState() = default;
    PoolState(const PoolState&) = delete;
    PoolState& operator=(const PoolState&) = delete;
};

struct SessionState {
    uint64_t session_id = 0;
    uint64_t fsid = 0;
    uint32_t rank = 0;
    uint64_t expire_ms = 0;
    uint32_t device_id = 0xFFFFFFFFu;
    std::vector<uint8_t> eid;
};

bool ResolveFarRange(const PoolState& pool, uint64_t gva, uint64_t size, FarSegment** seg,
                     uint64_t* offset)
{
    if (gva >= kHostGvaBase) {
        const uint64_t rel = gva - kHostGvaBase;
        const uint64_t total = static_cast<uint64_t>(pool.world) * pool.max_dram;
        if (rel < total && size <= total - rel && pool.host_seg.base != nullptr) {
            *seg = const_cast<FarSegment*>(&pool.host_seg);
            *offset = rel;
            return true;
        }
        return false;
    }
    if (gva >= kDeviceGvaBase) {
        const uint64_t rel = gva - kDeviceGvaBase;
        const uint64_t total = static_cast<uint64_t>(pool.world) * pool.max_hbm;
        if (rel < total && size <= total - rel && pool.device_seg.base != nullptr) {
            *seg = const_cast<FarSegment*>(&pool.device_seg);
            *offset = rel;
            return true;
        }
    }
    return false;
}

}  // namespace

struct PoolServer::Impl {
    std::mutex mutex;
    std::unordered_map<uint64_t, PoolState> pools;
    std::unordered_map<uint64_t, SessionState> sessions;
    uint64_t next_session = 1;
    IFarDevice* far_device = nullptr;

    int listen_fd = -1;
    uint16_t port = 0;
    std::atomic<bool> running{false};
    std::thread accept_thread;
    std::thread sweep_thread;
    std::mutex conn_mutex;
    std::vector<int> conns;

    void ReleaseSessionLocked(uint64_t session_id)
    {
        auto it = sessions.find(session_id);
        if (it == sessions.end()) {
            return;
        }
        auto pit = pools.find(it->second.fsid);
        if (pit != pools.end()) {
            PoolState& pool = pit->second;
            if (it->second.rank < pool.world && pool.rank_owner[it->second.rank] == session_id) {
                pool.rank_owner[it->second.rank] = 0;
            }
        }
        sessions.erase(it);
    }

    void Sweep()
    {
        const uint64_t now = NowMs();
        std::vector<uint64_t> expired;
        for (const auto& item : sessions) {
            if (now >= item.second.expire_ms) {
                expired.push_back(item.first);
            }
        }
        for (const uint64_t id : expired) {
            ReleaseSessionLocked(id);
        }
    }
};

PoolServer::PoolServer() : impl_(new Impl()) {}

PoolServer::~PoolServer()
{
    Stop();
}

uint16_t PoolServer::port() const
{
    return impl_->port;
}

void PoolServer::SetFarDevice(IFarDevice* device)
{
    impl_->far_device = device;
}

Status PoolServer::Start(const std::string& host, uint16_t port)
{
    if (impl_->running.load()) {
        return Status::Error(Code::Ebusy, "pool server already running");
    }
    impl_->listen_fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (impl_->listen_fd < 0) {
        return Status::Error(Code::Eio, "socket failed");
    }
    const int reuse = 1;
    ::setsockopt(impl_->listen_fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (host.empty() || host == "0.0.0.0") {
        addr.sin_addr.s_addr = INADDR_ANY;
    } else if (::inet_pton(AF_INET, host.c_str(), &addr.sin_addr) != 1) {
        ::close(impl_->listen_fd);
        impl_->listen_fd = -1;
        return Status::Error(Code::Einval, "invalid bind host");
    }
    if (::bind(impl_->listen_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(impl_->listen_fd);
        impl_->listen_fd = -1;
        return Status::Error(Code::Eio, "bind failed");
    }
    if (::listen(impl_->listen_fd, 64) != 0) {
        ::close(impl_->listen_fd);
        impl_->listen_fd = -1;
        return Status::Error(Code::Eio, "listen failed");
    }
    sockaddr_in bound{};
    socklen_t bound_len = sizeof(bound);
    if (::getsockname(impl_->listen_fd, reinterpret_cast<sockaddr*>(&bound), &bound_len) == 0) {
        impl_->port = ntohs(bound.sin_port);
    } else {
        impl_->port = port;
    }

    impl_->running.store(true);
    impl_->accept_thread = std::thread([this] {
        while (impl_->running.load()) {
            const int fd = ::accept(impl_->listen_fd, nullptr, nullptr);
            if (fd < 0) {
                if (!impl_->running.load()) {
                    break;
                }
                continue;
            }
            const int nodelay = 1;
            ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
            {
                std::lock_guard<std::mutex> guard(impl_->conn_mutex);
                impl_->conns.push_back(fd);
            }
            std::thread([this, fd] { ServeConnection(fd); }).detach();
        }
    });
    impl_->sweep_thread = std::thread([this] {
        while (impl_->running.load()) {
            {
                std::lock_guard<std::mutex> guard(impl_->mutex);
                impl_->Sweep();
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(kSweepIntervalMs));
        }
    });
    return Status::Ok();
}

void PoolServer::Stop()
{
    if (!impl_->running.exchange(false)) {
        return;
    }
    if (impl_->listen_fd >= 0) {
        ::shutdown(impl_->listen_fd, SHUT_RDWR);
        ::close(impl_->listen_fd);
        impl_->listen_fd = -1;
    }
    if (impl_->accept_thread.joinable()) {
        impl_->accept_thread.join();
    }
    if (impl_->sweep_thread.joinable()) {
        impl_->sweep_thread.join();
    }
    std::vector<int> conns;
    {
        std::lock_guard<std::mutex> guard(impl_->conn_mutex);
        conns.swap(impl_->conns);
    }
    for (const int fd : conns) {
        ::shutdown(fd, SHUT_RDWR);
        ::close(fd);
    }
    {
        std::lock_guard<std::mutex> guard(impl_->mutex);
        impl_->sessions.clear();
        impl_->pools.clear();
    }
}

void PoolServer::ServeConnection(int fd)
{
    while (impl_->running.load()) {
        control::Frame request;
        const Status rs = control::ReadFrame(fd, kIoTimeoutMs, &request);
        if (rs.IsError()) {
            if (rs.code() == Code::Etimedout) {
                continue;
            }
            break;
        }

        control::Frame response;
        response.flags = control::kFlagResponse;
        response.request_id = request.request_id;
        response.opcode = request.opcode;
        control::Reader reader;
        reader.data = request.payload.data();
        reader.size = request.payload.size();
        const uint64_t now = NowMs();
        uint32_t proto = control::kProtoError;

        control::Writer w;
        switch (request.opcode) {
            case control::kOpPoolCreate: {
                uint64_t fsid = 0;
                uint32_t world = 0;
                uint64_t dram = 0;
                uint64_t hbm = 0;
                if (reader.U64(&fsid).IsOk() && reader.U32(&world).IsOk() &&
                    reader.U64(&dram).IsOk() && reader.U64(&hbm).IsOk()) {
                    if (fsid == 0 || world == 0 || dram == 0 || dram % k2M != 0 ||
                        (hbm != 0 && hbm % k2M != 0)) {
                        proto = pool::proto::kInval;
                    } else {
                        std::lock_guard<std::mutex> guard(impl_->mutex);
                        if (impl_->pools.count(fsid) != 0) {
                            proto = pool::proto::kExists;
                        } else {
                            auto [it, inserted] = impl_->pools.try_emplace(fsid);
                            PoolState& pool = it->second;
                            pool.fsid = fsid;
                            pool.world = world;
                            pool.max_dram = dram;
                            pool.max_hbm = hbm;
                            pool.host_used.assign(world, 0);
                            pool.device_used.assign(world, 0);
                            pool.rank_owner.assign(world, 0);
                            if (!pool.host_seg.Init(static_cast<uint64_t>(world) * dram) ||
                                (hbm != 0 &&
                                 !pool.device_seg.Init(static_cast<uint64_t>(world) * hbm))) {
                                impl_->pools.erase(it);
                                proto = pool::proto::kNospc;
                            } else if (impl_->far_device != nullptr) {
                                std::vector<uint8_t> desc;
                                const Status ds = impl_->far_device->RegisterHostSegment(
                                    pool.host_seg.base, pool.host_seg.size, &desc);
                                if (ds.IsError()) {
                                    impl_->pools.erase(it);
                                    proto = pool::proto::kNospc;
                                } else {
                                    pool.far_desc = std::move(desc);
                                    proto = pool::proto::kOk;
                                }
                            } else {
                                proto = pool::proto::kOk;
                            }
                        }
                    }
                }
                break;
            }
            case control::kOpPoolJoin: {
                uint64_t fsid = 0;
                uint32_t requested = 0xFFFFFFFFu;
                uint32_t ttl_ms = 0;
                if (reader.U64(&fsid).IsOk() && reader.U32(&requested).IsOk() &&
                    reader.U32(&ttl_ms).IsOk()) {
                    std::lock_guard<std::mutex> guard(impl_->mutex);
                    auto it = impl_->pools.find(fsid);
                    if (it == impl_->pools.end()) {
                        proto = pool::proto::kNoent;
                    } else {
                        PoolState& pool = it->second;
                        int32_t target = -1;
                        if (requested == 0xFFFFFFFFu) {
                            for (uint32_t r = 0; r < pool.world; ++r) {
                                if (pool.rank_owner[r] == 0) {
                                    target = static_cast<int32_t>(r);
                                    break;
                                }
                            }
                        } else if (requested < pool.world) {
                            if (pool.rank_owner[requested] == 0) {
                                target = static_cast<int32_t>(requested);
                            }
                        }
                        if (target < 0) {
                            proto = pool::proto::kBusy;
                        } else {
                            const uint32_t rank = static_cast<uint32_t>(target);
                            const uint64_t session_id = impl_->next_session++;
                            SessionState session;
                            session.session_id = session_id;
                            session.fsid = fsid;
                            session.rank = rank;
                            session.expire_ms = now + ttl_ms;
                            impl_->sessions.emplace(session_id, session);
                            pool.rank_owner[rank] = session_id;
                            proto = pool::proto::kOk;
                            w.U64(session_id);
                            w.U32(rank);
                            w.U32(pool.world);
                            w.U64(pool.max_dram);
                            w.U64(pool.max_hbm);
                        }
                    }
                }
                break;
            }
            case control::kOpPoolRenew: {
                uint64_t session_id = 0;
                uint32_t ttl_ms = 0;
                if (reader.U64(&session_id).IsOk() && reader.U32(&ttl_ms).IsOk()) {
                    std::lock_guard<std::mutex> guard(impl_->mutex);
                    auto it = impl_->sessions.find(session_id);
                    if (it == impl_->sessions.end() || now >= it->second.expire_ms) {
                        if (it != impl_->sessions.end()) {
                            impl_->ReleaseSessionLocked(session_id);
                        }
                        proto = pool::proto::kStale;
                    } else {
                        it->second.expire_ms = now + ttl_ms;
                        proto = pool::proto::kOk;
                    }
                }
                break;
            }
            case control::kOpPoolLeave: {
                uint64_t session_id = 0;
                if (reader.U64(&session_id).IsOk()) {
                    std::lock_guard<std::mutex> guard(impl_->mutex);
                    if (impl_->sessions.count(session_id) == 0) {
                        proto = pool::proto::kStale;
                    } else {
                        impl_->ReleaseSessionLocked(session_id);
                        proto = pool::proto::kOk;
                    }
                }
                break;
            }
            case control::kOpPoolAlloc: {
                uint64_t session_id = 0;
                uint32_t media = 0;
                uint64_t size = 0;
                if (reader.U64(&session_id).IsOk() && reader.U32(&media).IsOk() &&
                    reader.U64(&size).IsOk()) {
                    std::lock_guard<std::mutex> guard(impl_->mutex);
                    auto it = impl_->sessions.find(session_id);
                    if (it == impl_->sessions.end() || now >= it->second.expire_ms) {
                        if (it != impl_->sessions.end()) {
                            impl_->ReleaseSessionLocked(session_id);
                        }
                        proto = pool::proto::kStale;
                    } else {
                        PoolState& pool = impl_->pools[it->second.fsid];
                        const uint32_t rank = it->second.rank;
                        const bool device = media == pool::proto::kMediaDevice;
                        const uint64_t slot = device ? pool.max_hbm : pool.max_dram;
                        if (slot == 0) {
                            proto = pool::proto::kNospc;
                        } else if (size == 0 || size % k2M != 0) {
                            proto = pool::proto::kInval;
                        } else {
                            uint64_t& used = device ? pool.device_used[rank] : pool.host_used[rank];
                            if (used + size > slot) {
                                proto = pool::proto::kNospc;
                            } else {
                                const uint64_t base =
                                    device ? kDeviceGvaBase : kHostGvaBase;
                                const uint64_t gva =
                                    base + static_cast<uint64_t>(rank) * slot + used;
                                used += size;
                                proto = pool::proto::kOk;
                                w.U64(gva);
                                w.U32(rank);
                                w.U64(size);
                            }
                        }
                    }
                }
                break;
            }
            case control::kOpPoolInfo: {
                uint64_t fsid = 0;
                if (reader.U64(&fsid).IsOk()) {
                    std::lock_guard<std::mutex> guard(impl_->mutex);
                    auto it = impl_->pools.find(fsid);
                    if (it == impl_->pools.end()) {
                        proto = pool::proto::kNoent;
                    } else {
                        uint32_t active = 0;
                        for (const auto& item : impl_->sessions) {
                            if (item.second.fsid == fsid) {
                                active += 1;
                            }
                        }
                        proto = pool::proto::kOk;
                        w.U32(it->second.world);
                        w.U64(it->second.max_dram);
                        w.U64(it->second.max_hbm);
                        w.U32(active);
                    }
                }
                break;
            }
            case control::kOpPoolRead: {
                uint64_t session_id = 0;
                uint64_t gva = 0;
                uint64_t size = 0;
                if (reader.U64(&session_id).IsOk() && reader.U64(&gva).IsOk() &&
                    reader.U64(&size).IsOk()) {
                    std::lock_guard<std::mutex> guard(impl_->mutex);
                    auto it = impl_->sessions.find(session_id);
                    if (it == impl_->sessions.end() || now >= it->second.expire_ms) {
                        if (it != impl_->sessions.end()) {
                            impl_->ReleaseSessionLocked(session_id);
                        }
                        proto = pool::proto::kStale;
                    } else {
                        PoolState& pool = impl_->pools[it->second.fsid];
                        FarSegment* seg = nullptr;
                        uint64_t offset = 0;
                        if (size == 0 || size > (1u << 20) * 16u ||
                            !ResolveFarRange(pool, gva, size, &seg, &offset)) {
                            proto = pool::proto::kInval;
                        } else {
                            proto = pool::proto::kOk;
                            w.Buf(static_cast<const uint8_t*>(seg->base) + offset,
                                  static_cast<size_t>(size));
                        }
                    }
                }
                break;
            }
            case control::kOpPoolWrite: {
                uint64_t session_id = 0;
                uint64_t gva = 0;
                uint64_t size = 0;
                if (reader.U64(&session_id).IsOk() && reader.U64(&gva).IsOk() &&
                    reader.U64(&size).IsOk() && request.payload.size() >= 24 + size) {
                    std::lock_guard<std::mutex> guard(impl_->mutex);
                    auto it = impl_->sessions.find(session_id);
                    if (it == impl_->sessions.end() || now >= it->second.expire_ms) {
                        if (it != impl_->sessions.end()) {
                            impl_->ReleaseSessionLocked(session_id);
                        }
                        proto = pool::proto::kStale;
                    } else {
                        PoolState& pool = impl_->pools[it->second.fsid];
                        FarSegment* seg = nullptr;
                        uint64_t offset = 0;
                        if (size == 0 || size > (1u << 20) * 16u ||
                            !ResolveFarRange(pool, gva, size, &seg, &offset)) {
                            proto = pool::proto::kInval;
                        } else {
                            std::memcpy(static_cast<uint8_t*>(seg->base) + offset,
                                        request.payload.data() + 24, static_cast<size_t>(size));
                            proto = pool::proto::kOk;
                        }
                    }
                }
                break;
            }
            case control::kOpPoolLink: {
                uint64_t session_id = 0;
                uint32_t rank = 0;
                uint32_t device_id = 0;
                if (reader.U64(&session_id).IsOk() && reader.U32(&rank).IsOk() &&
                    reader.U32(&device_id).IsOk() &&
                    request.payload.size() >= 16 + kEidWireLen) {
                    std::vector<uint8_t> eid(request.payload.begin() + 16,
                                             request.payload.begin() + 16 + kEidWireLen);
                    std::lock_guard<std::mutex> guard(impl_->mutex);
                    auto it = impl_->sessions.find(session_id);
                    if (it == impl_->sessions.end() || now >= it->second.expire_ms) {
                        if (it != impl_->sessions.end()) {
                            impl_->ReleaseSessionLocked(session_id);
                        }
                        proto = pool::proto::kStale;
                    } else if (rank != it->second.rank) {
                        proto = pool::proto::kInval;
                    } else {
                        it->second.device_id = device_id;
                        it->second.eid = std::move(eid);
                        const PoolState& pool = impl_->pools[it->second.fsid];
                        proto = pool::proto::kOk;
                        w.U32(pool.far_desc.empty() ? 0u : 1u);
                        w.U32(static_cast<uint32_t>(pool.far_desc.size()));
                        if (!pool.far_desc.empty()) {
                            w.Buf(pool.far_desc.data(), pool.far_desc.size());
                        }
                    }
                }
                break;
            }
            default:
                proto = control::kProtoError;
                break;
        }

        w.Prepend(proto);
        response.payload = w.buf;
        if (control::WriteFrame(fd, response, kIoTimeoutMs).IsError()) {
            break;
        }
    }
    {
        std::lock_guard<std::mutex> guard(impl_->conn_mutex);
        size_t kept = 0;
        for (size_t i = 0; i < impl_->conns.size(); ++i) {
            if (impl_->conns[i] != fd) {
                impl_->conns[kept++] = impl_->conns[i];
            }
        }
        impl_->conns.resize(kept);
    }
    ::close(fd);
}

}  // namespace jsfs::pool
