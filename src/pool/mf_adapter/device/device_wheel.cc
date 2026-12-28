#include "device_wheel.h"

#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <unordered_map>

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
    uint64_t channel;
    uint64_t status;
};

struct TableEntry {
    uint64_t dst;
    uint64_t src;
    uint32_t dir;
    uint32_t reserved;
    uint64_t len;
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
        uint64_t client_handle = 0;
        uint64_t server_handle = 0;
        uint64_t table_capacity = 0;
        void* table_buffer = nullptr;
        void* status_buffer = nullptr;
    };
    std::vector<Peer> peers;

    void* kernel_fn = nullptr;
    void* binary = nullptr;
    void* overflow_buf = nullptr;

    Status LoadEids(std::vector<std::vector<uint8_t>>* out);
    Status CreateEndpoint(const std::vector<std::vector<uint8_t>>& eids);
    Status ExchangeDescs();
    Status CreateChannels();
    Status RunPeer(Peer* peer, const std::vector<TableEntry>& entries,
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
        return s;
    }
    if (impl_->libs.rt().aclrt_set_device(config.device_id) != 0) {
        impl_->libs.Close();
        return Status::Error(Code::Enodev, "aclrtSetDevice failed");
    }
    if (impl_->libs.rt().aclrt_malloc(&impl_->overflow_buf, 8, 0) != 0 ||
        impl_->overflow_buf == nullptr) {
        impl_->libs.Close();
        return Status::Error(Code::Enodev, "overflow buffer alloc failed");
    }
    if (impl_->libs.rt().aclrt_memset(impl_->overflow_buf, 8, 0, 8) != 0) {
        impl_->libs.Close();
        return Status::Error(Code::Enodev, "overflow buffer memset failed");
    }
    if (impl_->libs.rt().aclrt_binary_load_from_file(config.fatbin.c_str(), nullptr,
                                                     &impl_->binary) != 0 ||
        impl_->binary == nullptr) {
        impl_->libs.Close();
        return Status::Error(Code::Enodev, "fatbin load failed: " + config.fatbin);
    }
    if (impl_->libs.rt().aclrt_binary_get_function(impl_->binary, "mf_batch_copy",
                                                   &impl_->kernel_fn) != 0 ||
        impl_->kernel_fn == nullptr) {
        impl_->libs.Close();
        return Status::Error(Code::Enodev, "kernel function not found: mf_batch_copy");
    }

    std::vector<std::vector<uint8_t>> eids;
    s = impl_->LoadEids(&eids);
    if (s.IsError()) {
        Shutdown();
        return s;
    }
    s = impl_->CreateEndpoint(eids);
    if (s.IsError()) {
        Shutdown();
        return s;
    }
    impl_->inited = true;
    return Status::Ok();
}

Status DeviceWheel::Impl::LoadEids(std::vector<std::vector<uint8_t>>* out)
{
    FILE* fp = std::fopen(config.eid_conf.c_str(), "r");
    if (fp == nullptr) {
        return Status::Error(Code::Enoent, "eid conf open failed: " + config.eid_conf);
    }
    std::vector<std::vector<uint8_t>> eids;
    char line[256] = {};
    while (std::fgets(line, sizeof(line), fp) != nullptr) {
        std::vector<uint8_t> eid(kCommAddrEidLen, 0);
        uint32_t nibbles = 0;
        bool valid = true;
        for (const char* p = line; *p != '\0' && *p != '\n' && *p != '\r'; ++p) {
            if (*p == ' ' || *p == '\t') {
                continue;
            }
            int32_t value = -1;
            if (*p >= '0' && *p <= '9') {
                value = *p - '0';
            } else if (*p >= 'a' && *p <= 'f') {
                value = *p - 'a' + 10;
            } else if (*p >= 'A' && *p <= 'F') {
                value = *p - 'A' + 10;
            } else {
                valid = false;
                break;
            }
            if (nibbles >= kCommAddrEidLen * 2) {
                valid = false;
                break;
            }
            if (nibbles % 2 == 0) {
                eid[nibbles / 2] = static_cast<uint8_t>(value << 4);
            } else {
                eid[nibbles / 2] |= static_cast<uint8_t>(value);
            }
            nibbles += 1;
        }
        if (!valid || nibbles != kCommAddrEidLen * 2) {
            std::fclose(fp);
            return Status::Error(Code::Einval, "eid conf line malformed");
        }
        eids.push_back(eid);
        if (eids.size() >= config.world) {
            break;
        }
    }
    std::fclose(fp);
    if (eids.size() < config.world) {
        return Status::Error(Code::Einval, "eid conf lines fewer than world");
    }
    *out = std::move(eids);
    return Status::Ok();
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
    for (uint32_t peer = 0; peer < world; ++peer) {
        if (peer == rank) {
            continue;
        }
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
        if (rank == src) {
            peers[peer].client_handle = handle;
        } else {
            peers[peer].server_handle = handle;
        }
    }

    const uint64_t deadline = NowMs() + config.link_timeout_ms;
    for (uint32_t peer = 0; peer < world; ++peer) {
        if (peer == rank) {
            continue;
        }
        uint64_t handle = peers[peer].client_handle;
        if (handle == 0) {
            handle = peers[peer].server_handle;
        }
        while (true) {
            int32_t status = 0;
            if (libs.hcomm().channel_get_status(&handle, 1, &status) != 0) {
                return Status::Error(Code::Enodev, "HcommChannelGetStatus failed");
            }
            if (status == 0) {
                break;
            }
            if (status >= 2) {
                return Status::Error(Code::Enodev, "channel link failed");
            }
            if (NowMs() > deadline) {
                return Status::Error(Code::Etimedout, "channel link timeout");
            }
            usleep(static_cast<useconds_t>(kLinkPollIntervalMs * 1000));
        }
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

    std::vector<std::vector<TableEntry>> tables(impl_->config.world);
    std::vector<std::vector<uint32_t>> indices(impl_->config.world);
    for (uint32_t i = 0; i < count; ++i) {
        const RoundSegment& seg = segments[i];
        void* local = nullptr;
        const uint64_t arena_base = impl_->arena.gva_base;
        const uint64_t arena_end = arena_base + impl_->arena.size;
        const bool src_device = impl_->arena.dev_ptr != nullptr && seg.src_gva >= arena_base &&
                                seg.src_gva < arena_end;
        const bool dst_device = impl_->arena.dev_ptr != nullptr && seg.dst_gva >= arena_base &&
                                seg.dst_gva < arena_end;

        if (seg.is_zero) {
            Status s = ArenaPtr(Gva::From(seg.dst_gva), &local);
            if (s.IsError()) {
                if (failed_index != nullptr) {
                    *failed_index = i;
                }
                return s;
            }
            if (impl_->libs.rt().aclrt_memset(local, static_cast<size_t>(seg.size), 0,
                                              static_cast<size_t>(seg.size)) != 0) {
                if (failed_index != nullptr) {
                    *failed_index = i;
                }
                return Status::Error(Code::Eio, "arena memset failed");
            }
            continue;
        }
        if (src_device && dst_device) {
            void* src = nullptr;
            Status s = ArenaPtr(Gva::From(seg.src_gva), &src);
            if (s.IsError()) {
                if (failed_index != nullptr) {
                    *failed_index = i;
                }
                return s;
            }
            s = ArenaPtr(Gva::From(seg.dst_gva), &local);
            if (s.IsError()) {
                if (failed_index != nullptr) {
                    *failed_index = i;
                }
                return s;
            }
            if (impl_->libs.rt().aclrt_memcpy(local, static_cast<size_t>(seg.size), src,
                                              static_cast<size_t>(seg.size), 3) != 0) {
                if (failed_index != nullptr) {
                    *failed_index = i;
                }
                return Status::Error(Code::Eio, "arena d2d memcpy failed");
            }
            continue;
        }
        if (!src_device && !dst_device) {
            if (failed_index != nullptr) {
                *failed_index = i;
            }
            return Status::Error(Code::Einval, "segment without arena side");
        }

        const uint64_t host_gva = src_device ? seg.dst_gva : seg.src_gva;
        const uint64_t host_rel = host_gva - impl_->config.host_gva_base;
        const uint64_t host_rank = host_rel / impl_->config.slot_size;
        const uint64_t host_offset = host_rel % impl_->config.slot_size;
        if (host_rank >= impl_->config.world) {
            if (failed_index != nullptr) {
                *failed_index = i;
            }
            return Status::Error(Code::Einval, "segment rank out of world");
        }

        Status s = ArenaPtr(Gva::From(src_device ? seg.src_gva : seg.dst_gva), &local);
        if (s.IsError()) {
            if (failed_index != nullptr) {
                *failed_index = i;
            }
            return s;
        }

        if (host_rank == impl_->config.rank) {
            void* host_ptr = impl_->own_slot + host_offset;
            if (impl_->libs.rt().aclrt_memcpy(src_device ? host_ptr : local,
                                              static_cast<size_t>(seg.size),
                                              src_device ? local : host_ptr,
                                              static_cast<size_t>(seg.size),
                                              src_device ? 1 : 3) != 0) {
                if (failed_index != nullptr) {
                    *failed_index = i;
                }
                return Status::Error(Code::Eio, "local h2d/d2h memcpy failed");
            }
            continue;
        }

        Impl::Peer& peer = impl_->peers[static_cast<uint32_t>(host_rank)];
        if (peer.client_handle == 0) {
            if (failed_index != nullptr) {
                *failed_index = i;
            }
            return Status::Error(Code::Enodev, "peer channel missing");
        }
        TableEntry entry;
        std::memset(&entry, 0, sizeof(entry));
        entry.len = seg.size;
        if (src_device) {
            entry.dst = peer.imported_base + host_offset;
            entry.src = reinterpret_cast<uint64_t>(local);
            entry.dir = 0;
        } else {
            entry.dst = reinterpret_cast<uint64_t>(local);
            entry.src = peer.imported_base + host_offset;
            entry.dir = 1;
        }
        tables[host_rank].push_back(entry);
        indices[host_rank].push_back(i);
    }

    for (uint32_t r = 0; r < impl_->config.world; ++r) {
        if (r == impl_->config.rank || tables[r].empty()) {
            continue;
        }
        Status s = impl_->RunPeer(&impl_->peers[r], tables[r], indices[r], failed_index);
        if (s.IsError()) {
            return s;
        }
    }
    return Status::Ok();
}

Status DeviceWheel::Impl::RunPeer(Peer* peer, const std::vector<TableEntry>& entries,
                                  const std::vector<uint32_t>& round_index,
                                  uint32_t* failed_index)
{
    const size_t bytes = entries.size() * kSegEntrySize;
    if (peer->table_capacity < bytes) {
        uint64_t capacity = peer->table_capacity == 0 ? 1024 : peer->table_capacity;
        while (capacity < bytes) {
            capacity *= 2;
        }
        void* fresh = nullptr;
        const size_t alloc = static_cast<size_t>(capacity);
        if (libs.rt().aclrt_malloc(&fresh, alloc, 0) != 0 || fresh == nullptr) {
            return Status::Error(Code::Enodev, "segment table alloc failed");
        }
        if (peer->table_buffer != nullptr) {
            libs.rt().aclrt_free(peer->table_buffer);
        }
        peer->table_buffer = fresh;
        peer->table_capacity = capacity;
    }
    if (peer->status_buffer == nullptr) {
        void* status = nullptr;
        if (libs.rt().aclrt_malloc(&status, static_cast<size_t>(kStatusSlotSize), 0) != 0 ||
            status == nullptr) {
            return Status::Error(Code::Enodev, "status buffer alloc failed");
        }
        peer->status_buffer = status;
    }

    if (libs.rt().aclrt_memcpy(peer->table_buffer, bytes, entries.data(), bytes, 1) != 0) {
        return Status::Error(Code::Eio, "segment table upload failed");
    }
    if (libs.rt().aclrt_memset(peer->status_buffer, static_cast<size_t>(kStatusSlotSize), 0,
                               static_cast<size_t>(kStatusSlotSize)) != 0) {
        return Status::Error(Code::Eio, "status clear failed");
    }

    KernelArgs args;
    args.segs = reinterpret_cast<uint64_t>(peer->table_buffer);
    args.seg_count = entries.size();
    args.channel = peer->client_handle;
    args.status = reinterpret_cast<uint64_t>(peer->status_buffer);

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

    const uint64_t deadline = NowMs() + config.link_timeout_ms;
    while (true) {
        uint64_t phase = 0;
        if (libs.rt().aclrt_memcpy(&phase, 8, peer->status_buffer, 8, 3) != 0) {
            return Status::Error(Code::Eio, "status read failed");
        }
        if ((phase >> 32) == 1) {
            uint64_t detail[2] = {0, 0};
            if (libs.rt().aclrt_memcpy(detail, 16,
                                       static_cast<uint8_t*>(peer->status_buffer) + 8, 16,
                                       3) != 0) {
                return Status::Error(Code::Eio, "status detail read failed");
            }
            const uint64_t err = phase & 0xFFFFFFFFull;
            if (err != 0) {
                const uint64_t failed_table_index = detail[1];
                if (failed_index != nullptr && failed_table_index < round_index.size()) {
                    *failed_index = round_index[static_cast<size_t>(failed_table_index)];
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
    for (Impl::Peer& peer : impl_->peers) {
        if (peer.client_handle != 0 || peer.server_handle != 0) {
            uint64_t handles[2] = {peer.client_handle, peer.server_handle};
            uint32_t live = 0;
            if (peer.client_handle != 0) {
                live += 1;
            }
            if (peer.server_handle != 0) {
                live += 1;
            }
            impl_->libs.hcomm().channel_destroy(handles, live);
        }
        if (peer.table_buffer != nullptr) {
            impl_->libs.rt().aclrt_free(peer.table_buffer);
            peer.table_buffer = nullptr;
        }
        if (peer.status_buffer != nullptr) {
            impl_->libs.rt().aclrt_free(peer.status_buffer);
            peer.status_buffer = nullptr;
        }
        peer.client_handle = 0;
        peer.server_handle = 0;
        peer.imported_base = 0;
    }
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
