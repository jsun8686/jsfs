#pragma once

#include <cstddef>
#include <cstdint>

namespace jsfs::pool {

constexpr uint32_t kCommAddrEidLen = 16;

enum class CommProtocol : int32_t {
    Hccs = 0,
    Roce = 1,
    Pcie = 2,
    UbCtp = 4,
};

enum class CommAddrType : int32_t {
    IpV4 = 0,
    IpV6 = 1,
    Id = 2,
    Eid = 3,
};

enum class EndpointLocType : int32_t {
    Device = 0,
    Host = 1,
};

enum class CommEngine : int32_t {
    Cpu = 0,
    Aicpu = 2,
    Aiv = 4,
};

enum class CommMemType : int32_t {
    Device = 0,
    Host = 1,
};

struct CommAddr {
    CommAddrType type;
    union {
        uint8_t raws[36];
        uint32_t id;
        uint8_t eid[kCommAddrEidLen];
    };
};

struct EndpointLoc {
    EndpointLocType loc_type;
    union {
        uint8_t raws[60];
        struct {
            uint32_t dev_phy_id;
            uint32_t super_dev_id;
            uint32_t server_idx;
            uint32_t super_pod_idx;
        } device;
    };
};

struct EndpointDesc {
    CommProtocol protocol;
    CommAddr comm_addr;
    EndpointLoc loc;
    union {
        uint8_t raws[52];
    };
};

struct CommMem {
    CommMemType type;
    void* addr;
    uint64_t size;
};

struct CommAbiHeader {
    uint32_t version;
    uint32_t magic_word;
    uint32_t size;
    uint32_t reserved;
};

constexpr uint32_t kChannelMagicWord = 0x0fcf0f0fu;
constexpr uint32_t kChannelVersion = 4u;

struct HcommChannelDesc {
    CommAbiHeader header;
    EndpointDesc remote_endpoint;
    uint32_t notify_num;
    bool exchange_all_mems;
    void** mem_handles;
    uint32_t mem_handle_num;
    void* socket;
    int32_t role;
    uint16_t port;
    union {
        uint8_t raws[128];
        struct {
            uint32_t sq_depth;
            uint32_t scq_depth;
        } ub_attr;
    };
    uint32_t qos;
    const char* channel_name;
};

}  // namespace jsfs::pool
