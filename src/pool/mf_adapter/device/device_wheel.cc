#include "device_wheel.h"

#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <vector>

#include "eid_conf.h"
#include "log.h"

#if JSFS_MF_CANN
#include "asccomm/asccomm_host.h"
#endif

namespace jsfs::pool {

namespace {

constexpr uint64_t kSegEntrySize = 32;
constexpr uint64_t kStatusSlotSize = 64;
constexpr uint64_t kLinkPollIntervalMs = 20;
constexpr uint32_t kPollIntervalUs = 100;
constexpr uint32_t kDescMagic = 0x4453464Du;
constexpr uint32_t kDescVersion = 1;
constexpr uint64_t kMaxMemDescLen = 512;
constexpr uint32_t kSchemModeAttr = 1;
constexpr uint32_t kEngineTypeAttr = 3;
constexpr uint32_t kTimeoutUsAttr = 8;
constexpr uint32_t kEngineTypeAiv = 1;
constexpr uint64_t kEntityHeaderSize = 24;
constexpr uint64_t kRemoteInfoSize = 32;
constexpr uint32_t kChannelIdxNone = 0xFFFFFFFFu;

struct DescRecord {
    uint32_t magic;
    uint32_t version;
    uint32_t reserved;
    uint32_t mem_desc_len;
    uint8_t mem_desc[kMaxMemDescLen];
};

struct KernelArgs {
    uint64_t segs;
    uint64_t seg_count;
    uint64_t channels;
    uint64_t channel_count;
    uint64_t status;
};

struct TableEntry {
    uint64_t dst;
    uint64_t src;
    uint64_t len;
    uint32_t dir;
    uint32_t channel_idx;
};

union LaunchAttrVal {
    uint8_t schem;
    int32_t engine;
    struct {
        uint32_t lo;
        uint32_t hi;
    } timeout;
    uint32_t rsv[4];
};

struct LaunchAttr {
    int32_t id;
    LaunchAttrVal value;
};

struct LaunchCfg {
    LaunchAttr* attrs;
    size_t num;
};

uint64_t NowMs()
{
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
}

}  // namespace

struct DeviceWheel::Impl {
    WheelHostConfig config;
    RuntimeLibs libs;
    bool inited = false;
    bool attached = false;

    void* endpoint = nullptr;
    void* own_mem_handle = nullptr;
    void* arena_mem_handle = nullptr;

    char* map = nullptr;
    char* own_slot = nullptr;
    char* desc_area = nullptr;
    uint64_t desc_stride = 0;

    struct Arena {
        uint64_t gva_base = 0;
        uint64_t size = 0;
        void* dev_ptr = nullptr;
    };
    Arena arena;

    struct Peer {
        EndpointDesc ep_desc;
        uint64_t imported_base = 0;
    };
    std::vector<Peer> peers;
    std::vector<uint32_t> peer_channel_idx;

    std::vector<uint64_t> channel_handles;
    void* channel_table_buffer = nullptr;
    uint64_t multi_entity = 0;
    uint64_t channel_array = 0;
    uint32_t channel_count = 0;

    void* table_buffer = nullptr;
    uint64_t table_capacity = 0;
    void* status_buffer = nullptr;

    void* kernel_fn = nullptr;
    void* binary = nullptr;
    void* overflow_buf = nullptr;

    Status LoadEids(std::vector<std::vector<uint8_t>>* out);
    Status CreateEndpoint(const std::vector<std::vector<uint8_t>>& eids);
    Status ExchangeDescs();
    Status CreateChannels();
    Status WaitChannelsReady();
    Status UploadChannelTable();
    Status RunRound(const std::vector<TableEntry>& entries,
                    const std::vector<uint32_t>& round_index, uint32_t* failed_index);
};

DeviceWheel::DeviceWheel() : impl_(std::make_unique<Impl>()) {}

DeviceWheel::~DeviceWheel()
{
    if (impl_->inited) {
        Shutdown();
    }
}

bool DeviceWheel::ready() const
{
    return impl_->inited;
}

Status DeviceWheel::Init(const WheelHostConfig& config)
{
    if (impl_->inited) {
        return Status::Error(Code::Ebusy, "wheel already inited");
    }
    if (config.world == 0 || config.rank >= config.world) {
        return Status::Error(Code::Einval, "invalid world/rank");
    }
    if (config.fatbin.empty()) {
        return Status::Error(Code::Einval, "fatbin path required");
    }
    if (config.slot_size == 0) {
        return Status::Error(Code::Einval, "slot size required");
    }
    impl_->config = config;

    Status s = RuntimeLibs::Load(config.rt_lib, config.hcomm_lib, &impl_->libs);
    if (s.IsError()) {
        JSFS_LOG_ERROR("wheel", "init failed: load runtime libs: %s", s.message().c_str());
        return s;
    }
    if (impl_->libs.rt().aclrt_set_device(config.device_id) != 0) {
        JSFS_LOG_ERROR("wheel", "init failed: aclrtSetDevice(%d)", config.device_id);
        impl_->libs.Close();
        return Status::Error(Code::Enodev, "aclrtSetDevice failed");
    }
    if (impl_->libs.rt().aclrt_malloc(&impl_->overflow_buf, 8, 0) != 0 ||
        impl_->overflow_buf == nullptr) {
        JSFS_LOG_ERROR("wheel", "init failed: aclrtMalloc overflow buffer");
        impl_->libs.Close();
        return Status::Error(Code::Enodev, "overflow buffer alloc failed");
    }
    if (impl_->libs.rt().aclrt_memset(impl_->overflow_buf, 8, 0, 8) != 0) {
        JSFS_LOG_ERROR("wheel", "init failed: aclrtMemset overflow buffer");
        impl_->libs.Close();
        return Status::Error(Code::Enodev, "overflow buffer memset failed");
    }
    if (impl_->libs.rt().aclrt_binary_load_from_file(config.fatbin.c_str(), nullptr,
                                                     &impl_->binary) != 0 ||
        impl_->binary == nullptr) {
        JSFS_LOG_ERROR("wheel", "init failed: aclrtBinaryLoadFromFile %s", config.fatbin.c_str());
        impl_->libs.Close();
        return Status::Error(Code::Enodev, "fatbin load failed: " + config.fatbin);
    }
    if (impl_->libs.rt().aclrt_binary_get_function(impl_->binary, "mf_batch_copy",
                                                   &impl_->kernel_fn) != 0 ||
        impl_->kernel_fn == nullptr) {
        JSFS_LOG_ERROR("wheel", "init failed: aclrtBinaryGetFunction mf_batch_copy");
        impl_->libs.Close();
        return Status::Error(Code::Enodev, "kernel function not found: mf_batch_copy");
    }

    std::vector<std::vector<uint8_t>> eids;
    s = impl_->LoadEids(&eids);
    if (s.IsError()) {
        JSFS_LOG_ERROR("wheel", "init failed: load eids: %s", s.message().c_str());
        Shutdown();
        return s;
    }
    s = impl_->CreateEndpoint(eids);
    if (s.IsError()) {
        JSFS_LOG_ERROR("wheel", "init failed: create endpoint: %s", s.message().c_str());
        Shutdown();
        return s;
    }
    impl_->inited = true;
    return Status::Ok();
}

Status DeviceWheel::Impl::LoadEids(std::vector<std::vector<uint8_t>>* out)
{
    return LoadEidConf(config.eid_conf, config.world, out);
}

Status DeviceWheel::Impl::CreateEndpoint(const std::vector<std::vector<uint8_t>>& eids)
{
    EndpointDesc desc;
    std::memset(&desc, 0, sizeof(desc));
    desc.protocol = CommProtocol::UbCtp;
    desc.comm_addr.type = CommAddrType::Eid;
    std::memcpy(desc.comm_addr.eid, eids[config.rank].data(), kCommAddrEidLen);
    desc.loc.loc_type = EndpointLocType::Device;
    desc.loc.device.dev_phy_id = static_cast<uint32_t>(config.device_id);

    if (libs.hcomm().endpoint_create(&desc, &endpoint) != 0 || endpoint == nullptr) {
        JSFS_LOG_ERROR("wheel", "init failed: HcommEndpointCreate rank=%u device=%d",
                       config.rank, config.device_id);
        return Status::Error(Code::Enodev, "HcommEndpointCreate failed");
    }
    peers.resize(config.world);
    for (uint32_t r = 0; r < config.world; ++r) {
        if (r == config.rank) {
            continue;
        }
        EndpointDesc peer;
        std::memset(&peer, 0, sizeof(peer));
        peer.protocol = CommProtocol::UbCtp;
        peer.comm_addr.type = CommAddrType::Eid;
        std::memcpy(peer.comm_addr.eid, eids[r].data(), kCommAddrEidLen);
        peer.loc.loc_type = EndpointLocType::Device;
        peer.loc.device.dev_phy_id = static_cast<uint32_t>(r);
        peers[r].ep_desc = peer;
    }
    return Status::Ok();
}

Status DeviceWheel::AttachPool(void* map, uint64_t own_slot_file_offset, uint64_t slot_size,
                               uint64_t desc_area_file_offset, uint64_t desc_stride)
{
    if (!impl_->inited) {
        return Status::Error(Code::Einval, "wheel not inited");
    }
    if (impl_->attached) {
        return Status::Error(Code::Ebusy, "pool already attached");
    }
    impl_->map = static_cast<char*>(map);
    impl_->own_slot = static_cast<char*>(map) + own_slot_file_offset;
    impl_->desc_area = static_cast<char*>(map) + desc_area_file_offset;
    impl_->desc_stride = desc_stride;

    CommMem slot;
    slot.type = CommMemType::Host;
    slot.addr = impl_->own_slot;
    slot.size = slot_size;
    if (impl_->libs.hcomm().mem_reg(impl_->endpoint, "jsfs_pool_slot", &slot,
                                    &impl_->own_mem_handle) != 0 ||
        impl_->own_mem_handle == nullptr) {
        JSFS_LOG_ERROR("wheel", "attach failed: HcommMemReg slot size=%llu",
                       static_cast<unsigned long long>(slot_size));
        return Status::Error(Code::Enodev, "HcommMemReg slot failed");
    }

    Status s = impl_->ExchangeDescs();
    if (s.IsError()) {
        return s;
    }
    s = impl_->CreateChannels();
    if (s.IsError()) {
        return s;
    }
    impl_->attached = true;
    return Status::Ok();
}

Status DeviceWheel::Impl::ExchangeDescs()
{
    char* own_desc = desc_area + static_cast<uint64_t>(config.rank) * desc_stride;
    DescRecord record;
    std::memset(&record, 0, sizeof(record));
    record.magic = kDescMagic;
    record.version = kDescVersion;
    void* desc = nullptr;
    uint32_t desc_len = 0;
    if (libs.hcomm().mem_export(endpoint, own_mem_handle, &desc, &desc_len) != 0 ||
        desc == nullptr || desc_len == 0 || desc_len > kMaxMemDescLen) {
        return Status::Error(Code::Enodev, "HcommMemExport failed");
    }
    record.mem_desc_len = desc_len;
    std::memcpy(record.mem_desc, desc, desc_len);
    std::memcpy(own_desc, &record, sizeof(record));

    const uint64_t deadline = NowMs() + config.link_timeout_ms;
    for (uint32_t r = 0; r < config.world; ++r) {
        if (r == config.rank) {
            continue;
        }
        while (true) {
            const DescRecord* peer = reinterpret_cast<const DescRecord*>(
                desc_area + static_cast<uint64_t>(r) * desc_stride);
            if (peer->magic == kDescMagic && peer->version == kDescVersion &&
                peer->mem_desc_len > 0 && peer->mem_desc_len <= kMaxMemDescLen) {
                CommMem remote;
                if (libs.hcomm().mem_import(endpoint, peer->mem_desc, peer->mem_desc_len,
                                            &remote) != 0 ||
                    remote.addr == nullptr) {
                    return Status::Error(Code::Enodev, "HcommMemImport failed");
                }
                peers[r].imported_base = reinterpret_cast<uint64_t>(remote.addr);
                break;
            }
            if (NowMs() > deadline) {
                return Status::Error(Code::Etimedout, "peer desc wait timeout");
            }
            usleep(static_cast<useconds_t>(kLinkPollIntervalMs * 1000));
        }
    }
    return Status::Ok();
}

Status DeviceWheel::Impl::CreateChannels()
{
    const uint32_t world = config.world;
    const uint32_t rank = config.rank;
    const uint32_t count = world - 1;
    peer_channel_idx.assign(world, kChannelIdxNone);
    std::vector<uint32_t> order;
    order.reserve(count);
    for (uint32_t r = 0; r < world; ++r) {
        if (r == rank) {
            continue;
        }
        peer_channel_idx[r] = static_cast<uint32_t>(order.size());
        order.push_back(r);
    }
    if (count == 0) {
        return Status::Ok();
    }

#if JSFS_MF_CANN
    static_assert(sizeof(EndpointDesc) == sizeof(::EndpointDesc), "endpoint desc layout drift");

    std::vector<::HcommChannelDesc> descs(count);
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t peer = order[i];
        const uint32_t src = rank < peer ? rank : peer;
        const uint32_t dst = rank < peer ? peer : rank;
        char name[32];
        std::snprintf(name, sizeof(name), "jsfs_mf_c_%u_%u", src, dst);
        const uint16_t port = static_cast<uint16_t>(20000u + src * 100u + dst);

        ::HcommChannelDesc desc;
        std::memset(&desc, 0, sizeof(desc));
        desc.header.version = HCOMM_CHANNEL_VERSION;
        desc.header.magicWord = HCOMM_CHANNEL_MAGIC_WORD;
        desc.header.size = sizeof(::HcommChannelDesc);
        std::memcpy(&desc.remoteEndpoint, &peers[peer].ep_desc, sizeof(::EndpointDesc));
        desc.notifyNum = 1;
        desc.exchangeAllMems = true;
        desc.memHandles = nullptr;
        desc.memHandleNum = 0;
        desc.socket = nullptr;
        desc.role = rank == src ? HCOMM_SOCKET_ROLE_CLIENT : HCOMM_SOCKET_ROLE_SERVER;
        desc.port = port;
        desc.qos = 0;
        desc.channelName = name;
        descs[i] = desc;
    }

    asc::multi_channel_handle entity = 0;
    const int32_t ret = asc::make_multi_channel_handle(endpoint, descs.data(), count, &entity);
    if (ret != 0 || entity == 0) {
        JSFS_LOG_ERROR("wheel", "make_multi_channel_handle failed ret=%d count=%u", ret, count);
        return Status::Error(Code::Enodev, "make_multi_channel_handle failed ret=" +
                                               std::to_string(ret));
    }
    multi_entity = entity;
    channel_count = count;
    channel_array = entity + kEntityHeaderSize + count * kRemoteInfoSize;
    return Status::Ok();
#else
    channel_handles.assign(count, 0);
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t peer = order[i];
        const uint32_t src = rank < peer ? rank : peer;
        const uint32_t dst = rank < peer ? peer : rank;
        char name[32];
        std::snprintf(name, sizeof(name), "jsfs_mf_c_%u_%u", src, dst);
        const uint16_t port = static_cast<uint16_t>(20000u + src * 100u + dst);

        HcommChannelDesc desc;
        std::memset(&desc, 0, sizeof(desc));
        desc.header.version = kChannelVersion;
        desc.header.magic_word = kChannelMagicWord;
        desc.header.size = sizeof(HcommChannelDesc);
        desc.remote_endpoint = peers[peer].ep_desc;
        desc.notify_num = 1;
        desc.exchange_all_mems = true;
        desc.mem_handles = nullptr;
        desc.mem_handle_num = 0;
        desc.socket = nullptr;
        desc.role = rank == src ? 0 : 1;
        desc.port = port;
        desc.qos = 0;
        desc.channel_name = name;

        uint64_t handle = 0;
        if (libs.hcomm().channel_create(endpoint, CommEngine::Aiv, &desc, 1, &handle) != 0 ||
            handle == 0) {
            return Status::Error(Code::Enodev, "HcommChannelCreate failed");
        }
        channel_handles[i] = handle;
    }
    Status s = WaitChannelsReady();
    if (s.IsError()) {
        return s;
    }
    s = UploadChannelTable();
    if (s.IsError()) {
        return s;
    }
    channel_count = count;
    channel_array = reinterpret_cast<uint64_t>(channel_table_buffer);
    return Status::Ok();
#endif
}

Status DeviceWheel::Impl::WaitChannelsReady()
{
    if (channel_handles.empty()) {
        return Status::Ok();
    }
    const uint64_t deadline = NowMs() + config.link_timeout_ms;
    std::vector<int32_t> status(channel_handles.size(), 0);
    while (true) {
        if (libs.hcomm().channel_get_status(channel_handles.data(),
                                            static_cast<uint32_t>(channel_handles.size()),
                                            status.data()) != 0) {
            return Status::Error(Code::Enodev, "HcommChannelGetStatus failed");
        }
        bool all_ready = true;
        for (int32_t item : status) {
            if (item >= 2) {
                return Status::Error(Code::Enodev, "channel link failed");
            }
            if (item != 0) {
                all_ready = false;
            }
        }
        if (all_ready) {
            return Status::Ok();
        }
        if (NowMs() > deadline) {
            return Status::Error(Code::Etimedout, "channel link timeout");
        }
        usleep(static_cast<useconds_t>(kLinkPollIntervalMs * 1000));
    }
}

Status DeviceWheel::Impl::UploadChannelTable()
{
    if (channel_handles.empty()) {
        return Status::Ok();
    }
    const size_t bytes = channel_handles.size() * sizeof(uint64_t);
    if (libs.rt().aclrt_malloc(&channel_table_buffer, bytes, 0) != 0 ||
        channel_table_buffer == nullptr) {
        return Status::Error(Code::Enodev, "channel table alloc failed");
    }
    if (libs.rt().aclrt_memcpy(channel_table_buffer, bytes, channel_handles.data(), bytes,
                               1) != 0) {
        return Status::Error(Code::Eio, "channel table upload failed");
    }
    return Status::Ok();
}

Status DeviceWheel::ArenaAlloc(uint64_t gva, uint64_t bytes)
{
    if (!impl_->inited) {
        return Status::Error(Code::Einval, "wheel not inited");
    }
    if (impl_->arena.dev_ptr != nullptr) {
        return Status::Error(Code::Ebusy, "arena already allocated");
    }
    if (bytes == 0) {
        return Status::Error(Code::Einval, "arena bytes required");
    }
    void* dev_ptr = nullptr;
    if (impl_->libs.rt().aclrt_malloc(&dev_ptr, static_cast<size_t>(bytes), 0) != 0 ||
        dev_ptr == nullptr) {
        return Status::Error(Code::Enodev, "arena alloc failed");
    }
    if (impl_->libs.rt().aclrt_memset(dev_ptr, static_cast<size_t>(bytes), 0,
                                      static_cast<size_t>(bytes)) != 0) {
        impl_->libs.rt().aclrt_free(dev_ptr);
        return Status::Error(Code::Enodev, "arena memset failed");
    }
    impl_->arena.gva_base = gva;
    impl_->arena.size = bytes;
    impl_->arena.dev_ptr = dev_ptr;
    return Status::Ok();
}

Status DeviceWheel::ArenaPtr(Gva gva, void** out) const
{
    if (out == nullptr) {
        return Status::Error(Code::Einval, "invalid args");
    }
    if (impl_->arena.dev_ptr == nullptr) {
        return Status::Error(Code::Enodev, "arena not allocated");
    }
    const uint64_t value = gva.Value();
    if (value < impl_->arena.gva_base ||
        value >= impl_->arena.gva_base + impl_->arena.size) {
        return Status::Error(Code::Einval, "gva outside arena");
    }
    *out = static_cast<uint8_t*>(impl_->arena.dev_ptr) + (value - impl_->arena.gva_base);
    return Status::Ok();
}

Status DeviceWheel::ExecuteRound(const RoundSegment* segments, uint32_t count,
                                 uint32_t* failed_index)
{
    if (!impl_->attached) {
        return Status::Error(Code::Einval, "pool not attached");
    }
    if (segments == nullptr || count == 0) {
        return Status::Error(Code::Einval, "empty round");
    }

    enum class EndKind { kArenaDev, kHostOwn, kHostPeer, kUserDev, kUserHost, kInvalid };

    const uint64_t arena_base = impl_->arena.gva_base;
    const uint64_t arena_end = arena_base + impl_->arena.size;
    const uint64_t host_base = impl_->config.host_gva_base;

    auto classify = [&](const RoundSegment& seg, bool is_src) -> EndKind {
        const uint32_t type = is_src ? seg.src_type : seg.dst_type;
        const uint64_t gva = is_src ? seg.src_gva : seg.dst_gva;
        if (type == static_cast<uint32_t>(AddrType::kDevice)) {
            return EndKind::kUserDev;
        }
        if (type == static_cast<uint32_t>(AddrType::kHost)) {
            return EndKind::kUserHost;
        }
        if (impl_->arena.dev_ptr != nullptr && gva >= arena_base && gva < arena_end) {
            return EndKind::kArenaDev;
        }
        if (gva >= host_base) {
            const uint64_t rel = gva - host_base;
            const uint64_t rank = rel / impl_->config.slot_size;
            if (rank >= impl_->config.world) {
                return EndKind::kInvalid;
            }
            return rank == impl_->config.rank ? EndKind::kHostOwn : EndKind::kHostPeer;
        }
        return EndKind::kInvalid;
    };

    auto is_dev = [](EndKind kind) {
        return kind == EndKind::kArenaDev || kind == EndKind::kUserDev;
    };
    auto is_local_host = [](EndKind kind) {
        return kind == EndKind::kHostOwn || kind == EndKind::kUserHost;
    };

    std::vector<std::vector<TableEntry>> tables(impl_->config.world);
    std::vector<std::vector<uint32_t>> indices(impl_->config.world);
    for (uint32_t i = 0; i < count; ++i) {
        const RoundSegment& seg = segments[i];
        const EndKind src_kind = classify(seg, true);
        const EndKind dst_kind = classify(seg, false);

        if (src_kind == EndKind::kInvalid || dst_kind == EndKind::kInvalid) {
            if (failed_index != nullptr) {
                *failed_index = i;
            }
            return Status::Error(Code::Einval, "segment endpoint outside pool");
        }

        if (seg.is_zero) {
            if (is_dev(dst_kind)) {
                if (impl_->libs.rt().aclrt_memset(seg.dst, static_cast<size_t>(seg.size), 0,
                                                  static_cast<size_t>(seg.size)) != 0) {
                    if (failed_index != nullptr) {
                        *failed_index = i;
                    }
                    return Status::Error(Code::Eio, "arena memset failed");
                }
            } else if (is_local_host(dst_kind)) {
                std::memset(seg.dst, 0, static_cast<size_t>(seg.size));
            } else {
                if (failed_index != nullptr) {
                    *failed_index = i;
                }
                return Status::Error(Code::Einval, "zero segment to peer host");
            }
            continue;
        }

        if (is_dev(src_kind) && is_dev(dst_kind)) {
            if (impl_->libs.rt().aclrt_memcpy(seg.dst, static_cast<size_t>(seg.size), seg.src,
                                              static_cast<size_t>(seg.size), 3) != 0) {
                if (failed_index != nullptr) {
                    *failed_index = i;
                }
                return Status::Error(Code::Eio, "device d2d memcpy failed");
            }
            continue;
        }

        if (is_dev(src_kind) || is_dev(dst_kind)) {
            const bool src_is_dev = is_dev(src_kind);
            const EndKind host_kind = src_is_dev ? dst_kind : src_kind;
            void* dev_ptr = src_is_dev ? seg.src : seg.dst;

            if (host_kind == EndKind::kHostPeer) {
                const uint64_t host_gva = src_is_dev ? seg.dst_gva : seg.src_gva;
                const uint64_t host_rel = host_gva - host_base;
                const uint64_t host_rank = host_rel / impl_->config.slot_size;
                const uint64_t host_offset = host_rel % impl_->config.slot_size;
                const uint32_t channel_idx =
                    impl_->peer_channel_idx[static_cast<uint32_t>(host_rank)];
                if (channel_idx == kChannelIdxNone || channel_idx >= impl_->channel_count) {
                    if (failed_index != nullptr) {
                        *failed_index = i;
                    }
                    return Status::Error(Code::Enodev, "peer channel missing");
                }
                const Impl::Peer& peer = impl_->peers[static_cast<uint32_t>(host_rank)];
                TableEntry entry;
                std::memset(&entry, 0, sizeof(entry));
                entry.len = seg.size;
                entry.channel_idx = channel_idx;
                if (src_is_dev) {
                    entry.dst = peer.imported_base + host_offset;
                    entry.src = reinterpret_cast<uint64_t>(dev_ptr);
                    entry.dir = 0;
                } else {
                    entry.dst = reinterpret_cast<uint64_t>(dev_ptr);
                    entry.src = peer.imported_base + host_offset;
                    entry.dir = 1;
                }
                tables[static_cast<uint32_t>(host_rank)].push_back(entry);
                indices[static_cast<uint32_t>(host_rank)].push_back(i);
                continue;
            }

            void* host_ptr = nullptr;
            if (host_kind == EndKind::kHostOwn) {
                const uint64_t host_gva = src_is_dev ? seg.dst_gva : seg.src_gva;
                const uint64_t host_offset = (host_gva - host_base) % impl_->config.slot_size;
                host_ptr = impl_->own_slot + host_offset;
            } else {
                host_ptr = src_is_dev ? seg.dst : seg.src;
            }
            if (impl_->libs.rt().aclrt_memcpy(src_is_dev ? host_ptr : dev_ptr,
                                              static_cast<size_t>(seg.size),
                                              src_is_dev ? dev_ptr : host_ptr,
                                              static_cast<size_t>(seg.size),
                                              src_is_dev ? 1 : 3) != 0) {
                if (failed_index != nullptr) {
                    *failed_index = i;
                }
                return Status::Error(Code::Eio, "local h2d/d2h memcpy failed");
            }
            continue;
        }

        if (src_kind == EndKind::kHostPeer || dst_kind == EndKind::kHostPeer) {
            if (failed_index != nullptr) {
                *failed_index = i;
            }
            return Status::Error(Code::Einval, "peer host paired with host endpoint");
        }
        std::memcpy(seg.dst, seg.src, static_cast<size_t>(seg.size));
    }

    std::vector<TableEntry> entries;
    std::vector<uint32_t> round_index;
    for (uint32_t r = 0; r < impl_->config.world; ++r) {
        entries.insert(entries.end(), tables[r].begin(), tables[r].end());
        round_index.insert(round_index.end(), indices[r].begin(), indices[r].end());
    }
    if (entries.empty()) {
        return Status::Ok();
    }
    return impl_->RunRound(entries, round_index, failed_index);
}

Status DeviceWheel::Impl::RunRound(const std::vector<TableEntry>& entries,
                                   const std::vector<uint32_t>& round_index,
                                   uint32_t* failed_index)
{
    const size_t bytes = entries.size() * kSegEntrySize;
    if (table_capacity < bytes) {
        uint64_t capacity = table_capacity == 0 ? 4096 : table_capacity;
        while (capacity < bytes) {
            capacity *= 2;
        }
        void* fresh = nullptr;
        const size_t alloc = static_cast<size_t>(capacity);
        if (libs.rt().aclrt_malloc(&fresh, alloc, 0) != 0 || fresh == nullptr) {
            return Status::Error(Code::Enodev, "segment table alloc failed");
        }
        if (table_buffer != nullptr) {
            libs.rt().aclrt_free(table_buffer);
        }
        table_buffer = fresh;
        table_capacity = capacity;
    }
    const size_t status_bytes = static_cast<size_t>(config.block_dim) * kStatusSlotSize;
    if (status_buffer == nullptr) {
        if (libs.rt().aclrt_malloc(&status_buffer, status_bytes, 0) != 0 ||
            status_buffer == nullptr) {
            return Status::Error(Code::Enodev, "status buffer alloc failed");
        }
    }
    if (libs.rt().aclrt_memcpy(table_buffer, bytes, entries.data(), bytes, 1) != 0) {
        return Status::Error(Code::Eio, "segment table upload failed");
    }
    if (libs.rt().aclrt_memset(status_buffer, status_bytes, 0, status_bytes) != 0) {
        return Status::Error(Code::Eio, "status clear failed");
    }

    KernelArgs args;
    args.segs = reinterpret_cast<uint64_t>(table_buffer);
    args.seg_count = entries.size();
    args.channels = channel_array;
    args.channel_count = channel_count;
    args.status = reinterpret_cast<uint64_t>(status_buffer);

    uint8_t buf[512];
    const size_t aligned = (sizeof(KernelArgs) + 7u) & ~static_cast<size_t>(7u);
    std::memset(buf, 0, sizeof(buf));
    std::memcpy(buf, &args, sizeof(args));
    std::memcpy(buf + aligned, &overflow_buf, 8);

    LaunchAttr attrs[3]{};
    attrs[0].id = kSchemModeAttr;
    attrs[0].value.schem = 1;
    attrs[1].id = kTimeoutUsAttr;
    attrs[1].value.timeout.lo = 60000000;
    attrs[1].value.timeout.hi = 0;
    attrs[2].id = kEngineTypeAttr;
    attrs[2].value.engine = kEngineTypeAiv;
    LaunchCfg cfg{attrs, 3};

    if (libs.rt().aclrt_launch_kernel_with_host_args(kernel_fn, config.block_dim, nullptr, &cfg,
                                                     buf, aligned + 8, nullptr, 0) != 0) {
        return Status::Error(Code::Eio, "kernel launch failed");
    }

    std::vector<uint8_t> snapshot(status_bytes);
    const uint64_t deadline = NowMs() + config.link_timeout_ms;
    while (true) {
        if (libs.rt().aclrt_memcpy(snapshot.data(), snapshot.size(), status_buffer,
                                   snapshot.size(), 3) != 0) {
            return Status::Error(Code::Eio, "status read failed");
        }
        bool all_done = true;
        uint64_t done = 0;
        uint64_t err = 0;
        uint64_t failed = 0xFFFFFFFFull;
        for (uint32_t core = 0; core < config.block_dim; ++core) {
            const uint64_t* slot = reinterpret_cast<const uint64_t*>(snapshot.data() +
                                                                     core * kStatusSlotSize);
            if ((slot[0] >> 32) != 1) {
                all_done = false;
                break;
            }
            done += slot[1];
            const uint64_t core_err = slot[0] & 0xFFFFFFFFull;
            if (core_err != 0 && err == 0) {
                err = core_err;
                failed = slot[2];
            }
        }
        if (all_done) {
            if (err != 0) {
                if (failed_index != nullptr && failed < round_index.size()) {
                    *failed_index = round_index[static_cast<size_t>(failed)];
                }
                return Status::Error(Code::Eio, "kernel failed err=0x" + std::to_string(err));
            }
            return Status::Ok();
        }
        if (NowMs() > deadline) {
            return Status::Error(Code::Etimedout, "kernel poll timeout");
        }
        usleep(kPollIntervalUs);
    }
}

Status DeviceWheel::Shutdown()
{
    if (!impl_->inited) {
        return Status::Ok();
    }
    if (impl_->table_buffer != nullptr) {
        impl_->libs.rt().aclrt_free(impl_->table_buffer);
        impl_->table_buffer = nullptr;
        impl_->table_capacity = 0;
    }
    if (impl_->status_buffer != nullptr) {
        impl_->libs.rt().aclrt_free(impl_->status_buffer);
        impl_->status_buffer = nullptr;
    }
#if JSFS_MF_CANN
    if (impl_->multi_entity != 0) {
        asc::destroy_multi_channel_handle(impl_->multi_entity);
        impl_->multi_entity = 0;
    }
#else
    if (!impl_->channel_handles.empty()) {
        impl_->libs.hcomm().channel_destroy(impl_->channel_handles.data(),
                                            static_cast<uint32_t>(impl_->channel_handles.size()));
    }
    if (impl_->channel_table_buffer != nullptr) {
        impl_->libs.rt().aclrt_free(impl_->channel_table_buffer);
        impl_->channel_table_buffer = nullptr;
    }
#endif
    impl_->channel_handles.clear();
    impl_->peer_channel_idx.clear();
    impl_->channel_array = 0;
    impl_->channel_count = 0;
    for (Impl::Peer& peer : impl_->peers) {
        peer.imported_base = 0;
    }
    impl_->peers.clear();
    if (impl_->arena_mem_handle != nullptr) {
        impl_->libs.hcomm().mem_unreg(impl_->endpoint, impl_->arena_mem_handle);
        impl_->arena_mem_handle = nullptr;
    }
    if (impl_->arena.dev_ptr != nullptr) {
        impl_->libs.rt().aclrt_free(impl_->arena.dev_ptr);
        impl_->arena.dev_ptr = nullptr;
    }
    impl_->arena.gva_base = 0;
    impl_->arena.size = 0;
    if (impl_->own_mem_handle != nullptr) {
        impl_->libs.hcomm().mem_unreg(impl_->endpoint, impl_->own_mem_handle);
        impl_->own_mem_handle = nullptr;
    }
    if (impl_->endpoint != nullptr) {
        impl_->libs.hcomm().endpoint_destroy(impl_->endpoint);
        impl_->endpoint = nullptr;
    }
    if (impl_->binary != nullptr) {
        impl_->libs.rt().aclrt_binary_unload(impl_->binary);
        impl_->binary = nullptr;
    }
    impl_->kernel_fn = nullptr;
    if (impl_->overflow_buf != nullptr) {
        impl_->libs.rt().aclrt_free(impl_->overflow_buf);
        impl_->overflow_buf = nullptr;
    }
    impl_->attached = false;
    impl_->inited = false;
    impl_->libs.Close();
    return Status::Ok();
}

}  // namespace jsfs::pool
