#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "gva.h"
#include "status.h"

namespace jsfs::meta {

constexpr uint32_t kMagic = 0x4A534653u;
constexpr uint32_t kFormatVersion = 1u;
constexpr uint64_t kMetaBlockSize = 4096;
constexpr uint64_t kDirPageSize = 16384;
constexpr uint64_t kChunkSize = 2ull * 1024ull * 1024ull;

enum RecordType : uint32_t {
    kRecordInvalid = 0,
    kRecordFile = 1,
    kRecordDir = 2,
    kRecordSymlink = 3,
};

enum ExtentState : uint32_t {
    kExtentFree = 0,
    kExtentAllocated = 1,
    kExtentCommitted = 2,
    kExtentDeleting = 3,
};

enum ValidKind : uint32_t {
    kValidNone = 0,
    kValidRange = 1,
    kValidBitmap = 2,
};

constexpr uint64_t kOfsMagic = 0x000;
constexpr uint64_t kOfsFormatVersion = 0x004;
constexpr uint64_t kOfsRecordType = 0x008;
constexpr uint64_t kOfsFlags = 0x00C;
constexpr uint64_t kOfsSelfGva = 0x010;
constexpr uint64_t kOfsFsid = 0x018;
constexpr uint64_t kOfsGeneration = 0x020;
constexpr uint64_t kOfsSequence = 0x028;
constexpr uint64_t kOfsMode = 0x030;
constexpr uint64_t kOfsUid = 0x034;
constexpr uint64_t kOfsGid = 0x038;
constexpr uint64_t kOfsNlink = 0x03C;
constexpr uint64_t kOfsSize = 0x040;
constexpr uint64_t kOfsAtime = 0x048;
constexpr uint64_t kOfsMtime = 0x050;
constexpr uint64_t kOfsCtime = 0x058;
constexpr uint64_t kOfsParentGva = 0x060;
constexpr uint64_t kOfsVersionField = 0x068;
constexpr uint64_t kOfsPayloadGva = 0x070;
constexpr uint64_t kOfsInlineCount = 0x078;
constexpr uint64_t kOfsSessionRefs = 0x07C;
constexpr uint64_t kOfsWriterHint = 0x080;
constexpr uint64_t kOfsHeaderCrc = 0x090;
constexpr uint64_t kOfsHeaderCrcEnd = 0x090;
constexpr uint64_t kOfsInlinePayload = 0x0A0;
constexpr uint64_t kOfsPayloadCrc = 0xFE0;
constexpr uint64_t kInlinePayloadSize = kOfsPayloadCrc - kOfsInlinePayload;

constexpr uint32_t kInlineDirEntries = 40;
constexpr uint32_t kInlineExtents = 61;
constexpr uint64_t kDirEntrySize = 96;
constexpr uint64_t kExtentRecordSize = 64;
constexpr uint32_t kDirSlotsPerPage = (kDirPageSize - 0x40) / kDirEntrySize;
constexpr uint32_t kExtentSlotsPerPage = (kDirPageSize - 0x40) / kExtentRecordSize;
constexpr uint32_t kNameInlineMax = 67;

constexpr uint64_t kPageOfsGva = 0x00;
constexpr uint64_t kPageOfsOwnerGva = 0x08;
constexpr uint64_t kPageOfsGeneration = 0x10;
constexpr uint64_t kPageOfsVersion = 0x18;
constexpr uint64_t kPageOfsCount = 0x20;
constexpr uint64_t kPageOfsFirstFree = 0x24;
constexpr uint64_t kPageOfsNextGva = 0x28;
constexpr uint64_t kPageOfsPrevGva = 0x30;
constexpr uint64_t kPageOfsCrc = 0x3C;
constexpr uint64_t kPageOfsSlots = 0x40;

constexpr uint64_t kSuperOfsMagic = 0x000;
constexpr uint64_t kSuperOfsFormatVersion = 0x004;
constexpr uint64_t kSuperOfsFsid = 0x008;
constexpr uint64_t kSuperOfsClusterUuid = 0x010;
constexpr uint64_t kSuperOfsSequence = 0x018;
constexpr uint64_t kSuperOfsRootGva = 0x020;
constexpr uint64_t kSuperOfsRootGen = 0x028;
constexpr uint64_t kSuperOfsChunkSize = 0x030;
constexpr uint64_t kSuperOfsSlabDefault = 0x034;
constexpr uint64_t kSuperOfsMaxDram = 0x038;
constexpr uint64_t kSuperOfsMaxHbm = 0x040;
constexpr uint64_t kSuperOfsDataOpType = 0x048;
constexpr uint64_t kSuperOfsFeatures = 0x050;
constexpr uint64_t kSuperOfsRoCompat = 0x058;
constexpr uint64_t kSuperOfsCrc = 0x060;
constexpr uint64_t kSuperRecordSize = 4096;
constexpr uint64_t kSuperRecordDelta = 0x1000;

struct ExtentModel {
    uint64_t logical_start = 0;
    uint32_t chunk_count = 0;
    uint32_t state = kExtentFree;
    Gva data_gva;
    uint32_t owner_rank = 0;
    uint32_t valid_kind = kValidNone;
    uint64_t physical_length = 0;
    uint64_t block_generation = 0;
    uint64_t valid_off = 0;
    uint64_t valid_len = 0;
};

struct DirEntryModel {
    uint64_t name_hash = 0;
    Gva child_gva;
    uint64_t child_gen = 0;
    uint16_t name_len = 0;
    uint8_t type = kRecordInvalid;
    uint8_t state = 0;
    std::string name;
};

struct SuperblockData {
    uint64_t fsid = 0;
    uint64_t cluster_uuid = 0;
    uint64_t sequence = 0;
    Gva root_inode_gva;
    uint64_t root_gen = 0;
    uint32_t chunk_size = 0;
    uint32_t slab_default = 0;
    uint64_t max_dram_size = 0;
    uint64_t max_hbm_size = 0;
    uint32_t data_op_type = 0;
    uint32_t world_size = 0;
    uint64_t features = 0;
    uint64_t ro_compat = 0;
};

class MetaBlockView {
public:
    explicit MetaBlockView(const void* raw) noexcept
        : raw_(static_cast<uint8_t*>(const_cast<void*>(raw)))
    {
    }

    uint32_t magic() const;
    uint32_t format_version() const;
    uint32_t record_type() const;
    uint32_t flags() const;
    Gva self_gva() const;
    uint64_t fsid() const;
    uint64_t generation() const;
    uint64_t sequence() const;
    uint32_t mode() const;
    uint32_t uid() const;
    uint32_t gid() const;
    uint32_t nlink() const;
    uint64_t size() const;
    uint64_t atime() const;
    uint64_t mtime() const;
    uint64_t ctime() const;
    Gva parent_gva() const;
    uint64_t version_field() const;
    Gva payload_gva() const;
    uint32_t inline_count() const;
    uint32_t session_refs() const;
    uint64_t writer_hint() const;
    uint32_t header_crc() const;
    uint32_t payload_crc() const;

    void set_record_type(uint32_t v);
    void set_flags(uint32_t v);
    void set_self_gva(Gva v);
    void set_fsid(uint64_t v);
    void set_generation(uint64_t v);
    void set_sequence(uint64_t v);
    void set_mode(uint32_t v);
    void set_uid(uint32_t v);
    void set_gid(uint32_t v);
    void set_nlink(uint32_t v);
    void set_size(uint64_t v);
    void set_atime(uint64_t v);
    void set_mtime(uint64_t v);
    void set_ctime(uint64_t v);
    void set_parent_gva(Gva v);
    void set_version_field(uint64_t v);
    void set_payload_gva(Gva v);
    void set_inline_count(uint32_t v);
    void set_session_refs(uint32_t v);
    void set_writer_hint(uint64_t v);

    bool HeaderCrcOk() const;
    bool PayloadCrcOk() const;
    void RecomputeCrc();
    void RecomputePayloadCrc();

    uint8_t* raw() noexcept;
    const uint8_t* raw() const noexcept;

private:
    uint32_t ComputeHeaderCrc() const;
    uint32_t ComputePayloadCrc() const;

    uint8_t* raw_;
};

class ExtentRecordView {
public:
    explicit ExtentRecordView(const void* raw) noexcept
        : raw_(static_cast<uint8_t*>(const_cast<void*>(raw)))
    {
    }

    uint64_t logical_start() const;
    uint32_t chunk_count() const;
    uint32_t state() const;
    Gva data_gva() const;
    uint32_t owner_rank() const;
    uint32_t valid_kind() const;
    uint64_t physical_length() const;
    uint64_t block_generation() const;
    uint64_t valid_off() const;
    uint64_t valid_len() const;

    void set_logical_start(uint64_t v);
    void set_chunk_count(uint32_t v);
    void set_state(uint32_t v);
    void set_data_gva(Gva v);
    void set_owner_rank(uint32_t v);
    void set_valid_kind(uint32_t v);
    void set_physical_length(uint64_t v);
    void set_block_generation(uint64_t v);
    void set_valid_off(uint64_t v);
    void set_valid_len(uint64_t v);

    void Load(ExtentModel* out) const;
    void Store(const ExtentModel& model);

private:
    uint8_t* raw_;
};

class DirEntryView {
public:
    explicit DirEntryView(const void* raw) noexcept
        : raw_(static_cast<uint8_t*>(const_cast<void*>(raw)))
    {
    }

    const uint8_t* raw() const noexcept
    {
        return raw_;
    }

    uint8_t* raw() noexcept
    {
        return raw_;
    }

    uint64_t name_hash() const;
    Gva child_gva() const;
    uint64_t child_gen() const;
    uint16_t name_len() const;
    uint8_t type() const;
    uint8_t state() const;

    void set_name_hash(uint64_t v);
    void set_child_gva(Gva v);
    void set_child_gen(uint64_t v);
    void set_name_len(uint16_t v);
    void set_type(uint8_t v);
    void set_state(uint8_t v);

    void ReadName(char* out, uint16_t* len) const;
    void WriteName(std::string_view name);

    void Load(DirEntryModel* out) const;
    void Store(const DirEntryModel& model);

    static constexpr uint8_t kSlotEmpty = 0;
    static constexpr uint8_t kSlotUsed = 1;
    static constexpr uint8_t kSlotTombstone = 2;

private:
    uint8_t* raw_;
};

class PageView {
public:
    explicit PageView(const void* raw) noexcept
        : raw_(static_cast<uint8_t*>(const_cast<void*>(raw)))
    {
    }

    Gva page_gva() const;
    Gva owner_gva() const;
    uint64_t generation() const;
    uint64_t version() const;
    uint32_t count() const;
    uint32_t first_free() const;
    Gva next_gva() const;
    Gva prev_gva() const;
    uint32_t crc() const;

    void set_page_gva(Gva v);
    void set_owner_gva(Gva v);
    void set_generation(uint64_t v);
    void set_version(uint64_t v);
    void set_count(uint32_t v);
    void set_first_free(uint32_t v);
    void set_next_gva(Gva v);
    void set_prev_gva(Gva v);

    bool CrcOk() const;
    void RecomputeCrc();
    void ZeroSlots();

    uint8_t* slot(uint32_t index, uint64_t slot_size);
    const uint8_t* slot(uint32_t index, uint64_t slot_size) const;

private:
    uint32_t ComputeCrc() const;

    uint8_t* raw_;
};

class SuperblockView {
public:
    explicit SuperblockView(const void* raw) noexcept
        : raw_(static_cast<uint8_t*>(const_cast<void*>(raw)))
    {
    }

    uint32_t magic() const;
    uint32_t format_version() const;
    uint64_t fsid() const;
    uint64_t cluster_uuid() const;
    uint64_t sequence() const;
    Gva root_inode_gva() const;
    uint64_t root_gen() const;
    uint32_t chunk_size() const;
    uint32_t slab_default() const;
    uint64_t max_dram_size() const;
    uint64_t max_hbm_size() const;
    uint32_t data_op_type() const;
    uint32_t world_size() const;
    uint64_t features() const;
    uint64_t ro_compat() const;

    void Store(const SuperblockData& data);
    void Load(SuperblockData* out) const;

    bool CrcOk() const;
    void RecomputeCrc();

private:
    uint32_t ComputeCrc() const;

    uint8_t* raw_;
};

uint64_t HashName(std::string_view name) noexcept;

}  // namespace jsfs::meta
