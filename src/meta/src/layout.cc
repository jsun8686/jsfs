#include "layout.h"

#include <algorithm>
#include <cstring>

#include "layout_codec.h"

namespace jsfs::meta {

namespace {

void PutU32(uint8_t* raw, uint64_t ofs, uint32_t v)
{
    jsfs::PutU32Le(raw + ofs, v);
}

void PutU64(uint8_t* raw, uint64_t ofs, uint64_t v)
{
    jsfs::PutU64Le(raw + ofs, v);
}

void PutU16(uint8_t* raw, uint64_t ofs, uint16_t v)
{
    jsfs::PutU16Le(raw + ofs, v);
}

uint32_t GetU32(const uint8_t* raw, uint64_t ofs)
{
    return jsfs::GetU32Le(raw + ofs);
}

uint64_t GetU64(const uint8_t* raw, uint64_t ofs)
{
    return jsfs::GetU64Le(raw + ofs);
}

uint16_t GetU16(const uint8_t* raw, uint64_t ofs)
{
    return jsfs::GetU16Le(raw + ofs);
}

}  // namespace

uint32_t MetaBlockView::magic() const
{
    return GetU32(raw_, kOfsMagic);
}

uint32_t MetaBlockView::format_version() const
{
    return GetU32(raw_, kOfsFormatVersion);
}

uint32_t MetaBlockView::record_type() const
{
    return GetU32(raw_, kOfsRecordType);
}

uint32_t MetaBlockView::flags() const
{
    return GetU32(raw_, kOfsFlags);
}

Gva MetaBlockView::self_gva() const
{
    return Gva::From(GetU64(raw_, kOfsSelfGva));
}

uint64_t MetaBlockView::fsid() const
{
    return GetU64(raw_, kOfsFsid);
}

uint64_t MetaBlockView::generation() const
{
    return GetU64(raw_, kOfsGeneration);
}

uint64_t MetaBlockView::sequence() const
{
    return GetU64(raw_, kOfsSequence);
}

uint32_t MetaBlockView::mode() const
{
    return GetU32(raw_, kOfsMode);
}

uint32_t MetaBlockView::uid() const
{
    return GetU32(raw_, kOfsUid);
}

uint32_t MetaBlockView::gid() const
{
    return GetU32(raw_, kOfsGid);
}

uint32_t MetaBlockView::nlink() const
{
    return GetU32(raw_, kOfsNlink);
}

uint64_t MetaBlockView::size() const
{
    return GetU64(raw_, kOfsSize);
}

uint64_t MetaBlockView::atime() const
{
    return GetU64(raw_, kOfsAtime);
}

uint64_t MetaBlockView::mtime() const
{
    return GetU64(raw_, kOfsMtime);
}

uint64_t MetaBlockView::ctime() const
{
    return GetU64(raw_, kOfsCtime);
}

Gva MetaBlockView::parent_gva() const
{
    return Gva::From(GetU64(raw_, kOfsParentGva));
}

uint64_t MetaBlockView::version_field() const
{
    return GetU64(raw_, kOfsVersionField);
}

Gva MetaBlockView::payload_gva() const
{
    return Gva::From(GetU64(raw_, kOfsPayloadGva));
}

uint32_t MetaBlockView::inline_count() const
{
    return GetU32(raw_, kOfsInlineCount);
}

uint32_t MetaBlockView::session_refs() const
{
    return GetU32(raw_, kOfsSessionRefs);
}

uint64_t MetaBlockView::writer_hint() const
{
    return GetU64(raw_, kOfsWriterHint);
}

uint32_t MetaBlockView::header_crc() const
{
    return GetU32(raw_, kOfsHeaderCrc);
}

uint32_t MetaBlockView::payload_crc() const
{
    return GetU32(raw_, kOfsPayloadCrc);
}

void MetaBlockView::set_record_type(uint32_t v)
{
    PutU32(raw_, kOfsRecordType, v);
}

void MetaBlockView::set_flags(uint32_t v)
{
    PutU32(raw_, kOfsFlags, v);
}

void MetaBlockView::set_self_gva(Gva v)
{
    PutU64(raw_, kOfsSelfGva, v.Value());
}

void MetaBlockView::set_fsid(uint64_t v)
{
    PutU64(raw_, kOfsFsid, v);
}

void MetaBlockView::set_generation(uint64_t v)
{
    PutU64(raw_, kOfsGeneration, v);
}

void MetaBlockView::set_sequence(uint64_t v)
{
    PutU64(raw_, kOfsSequence, v);
}

void MetaBlockView::set_mode(uint32_t v)
{
    PutU32(raw_, kOfsMode, v);
}

void MetaBlockView::set_uid(uint32_t v)
{
    PutU32(raw_, kOfsUid, v);
}

void MetaBlockView::set_gid(uint32_t v)
{
    PutU32(raw_, kOfsGid, v);
}

void MetaBlockView::set_nlink(uint32_t v)
{
    PutU32(raw_, kOfsNlink, v);
}

void MetaBlockView::set_size(uint64_t v)
{
    PutU64(raw_, kOfsSize, v);
}

void MetaBlockView::set_atime(uint64_t v)
{
    PutU64(raw_, kOfsAtime, v);
}

void MetaBlockView::set_mtime(uint64_t v)
{
    PutU64(raw_, kOfsMtime, v);
}

void MetaBlockView::set_ctime(uint64_t v)
{
    PutU64(raw_, kOfsCtime, v);
}

void MetaBlockView::set_parent_gva(Gva v)
{
    PutU64(raw_, kOfsParentGva, v.Value());
}

void MetaBlockView::set_version_field(uint64_t v)
{
    PutU64(raw_, kOfsVersionField, v);
}

void MetaBlockView::set_payload_gva(Gva v)
{
    PutU64(raw_, kOfsPayloadGva, v.Value());
}

void MetaBlockView::set_inline_count(uint32_t v)
{
    PutU32(raw_, kOfsInlineCount, v);
}

void MetaBlockView::set_session_refs(uint32_t v)
{
    PutU32(raw_, kOfsSessionRefs, v);
}

void MetaBlockView::set_writer_hint(uint64_t v)
{
    PutU64(raw_, kOfsWriterHint, v);
}

uint32_t MetaBlockView::ComputeHeaderCrc() const
{
    return jsfs::Crc32c(raw_, kOfsHeaderCrcEnd);
}

uint32_t MetaBlockView::ComputePayloadCrc() const
{
    return jsfs::Crc32c(raw_ + kOfsInlinePayload, kInlinePayloadSize);
}

bool MetaBlockView::HeaderCrcOk() const
{
    return ComputeHeaderCrc() == header_crc();
}

bool MetaBlockView::PayloadCrcOk() const
{
    return ComputePayloadCrc() == payload_crc();
}

void MetaBlockView::RecomputeCrc()
{
    PutU32(raw_, kOfsHeaderCrc, ComputeHeaderCrc());
    PutU32(raw_, kOfsPayloadCrc, ComputePayloadCrc());
}

void MetaBlockView::RecomputePayloadCrc()
{
    PutU32(raw_, kOfsPayloadCrc, ComputePayloadCrc());
}

uint8_t* MetaBlockView::raw() noexcept
{
    return raw_;
}

const uint8_t* MetaBlockView::raw() const noexcept
{
    return raw_;
}

uint64_t ExtentRecordView::logical_start() const
{
    return GetU64(raw_, 0x00);
}

uint32_t ExtentRecordView::chunk_count() const
{
    return GetU32(raw_, 0x08);
}

uint32_t ExtentRecordView::state() const
{
    return GetU32(raw_, 0x0C);
}

Gva ExtentRecordView::data_gva() const
{
    return Gva::From(GetU64(raw_, 0x10));
}

uint32_t ExtentRecordView::owner_rank() const
{
    return GetU32(raw_, 0x18);
}

uint32_t ExtentRecordView::valid_kind() const
{
    return GetU32(raw_, 0x1C);
}

uint64_t ExtentRecordView::physical_length() const
{
    return GetU64(raw_, 0x20);
}

uint64_t ExtentRecordView::block_generation() const
{
    return GetU64(raw_, 0x28);
}

uint64_t ExtentRecordView::valid_off() const
{
    return GetU64(raw_, 0x30);
}

uint64_t ExtentRecordView::valid_len() const
{
    return GetU64(raw_, 0x38);
}

void ExtentRecordView::set_logical_start(uint64_t v)
{
    PutU64(raw_, 0x00, v);
}

void ExtentRecordView::set_chunk_count(uint32_t v)
{
    PutU32(raw_, 0x08, v);
}

void ExtentRecordView::set_state(uint32_t v)
{
    PutU32(raw_, 0x0C, v);
}

void ExtentRecordView::set_data_gva(Gva v)
{
    PutU64(raw_, 0x10, v.Value());
}

void ExtentRecordView::set_owner_rank(uint32_t v)
{
    PutU32(raw_, 0x18, v);
}

void ExtentRecordView::set_valid_kind(uint32_t v)
{
    PutU32(raw_, 0x1C, v);
}

void ExtentRecordView::set_physical_length(uint64_t v)
{
    PutU64(raw_, 0x20, v);
}

void ExtentRecordView::set_block_generation(uint64_t v)
{
    PutU64(raw_, 0x28, v);
}

void ExtentRecordView::set_valid_off(uint64_t v)
{
    PutU64(raw_, 0x30, v);
}

void ExtentRecordView::set_valid_len(uint64_t v)
{
    PutU64(raw_, 0x38, v);
}

void ExtentRecordView::Load(ExtentModel* out) const
{
    out->logical_start = logical_start();
    out->chunk_count = chunk_count();
    out->state = state();
    out->data_gva = data_gva();
    out->owner_rank = owner_rank();
    out->valid_kind = valid_kind();
    out->physical_length = physical_length();
    out->block_generation = block_generation();
    out->valid_off = valid_off();
    out->valid_len = valid_len();
}

void ExtentRecordView::Store(const ExtentModel& model)
{
    set_logical_start(model.logical_start);
    set_chunk_count(model.chunk_count);
    set_state(model.state);
    set_data_gva(model.data_gva);
    set_owner_rank(model.owner_rank);
    set_valid_kind(model.valid_kind);
    set_physical_length(model.physical_length);
    set_block_generation(model.block_generation);
    set_valid_off(model.valid_off);
    set_valid_len(model.valid_len);
}

uint64_t DirEntryView::name_hash() const
{
    return GetU64(raw_, 0x00);
}

Gva DirEntryView::child_gva() const
{
    return Gva::From(GetU64(raw_, 0x08));
}

uint64_t DirEntryView::child_gen() const
{
    return GetU64(raw_, 0x10);
}

uint16_t DirEntryView::name_len() const
{
    return GetU16(raw_, 0x18);
}

uint8_t DirEntryView::type() const
{
    return raw_[0x1A];
}

uint8_t DirEntryView::state() const
{
    return raw_[0x1B];
}

void DirEntryView::set_name_hash(uint64_t v)
{
    PutU64(raw_, 0x00, v);
}

void DirEntryView::set_child_gva(Gva v)
{
    PutU64(raw_, 0x08, v.Value());
}

void DirEntryView::set_child_gen(uint64_t v)
{
    PutU64(raw_, 0x10, v);
}

void DirEntryView::set_name_len(uint16_t v)
{
    PutU16(raw_, 0x18, v);
}

void DirEntryView::set_type(uint8_t v)
{
    raw_[0x1A] = v;
}

void DirEntryView::set_state(uint8_t v)
{
    raw_[0x1B] = v;
}

void DirEntryView::ReadName(char* out, uint16_t* len) const
{
    const uint16_t n = name_len();
    std::memcpy(out, raw_ + 0x1C, n);
    *len = n;
}

void DirEntryView::WriteName(std::string_view name)
{
    std::memcpy(raw_ + 0x1C, name.data(), name.size());
    set_name_len(static_cast<uint16_t>(name.size()));
}

void DirEntryView::Load(DirEntryModel* out) const
{
    out->name_hash = name_hash();
    out->child_gva = child_gva();
    out->child_gen = child_gen();
    out->name_len = name_len();
    out->type = type();
    out->state = state();
    out->name.resize(name_len());
    if (out->name_len > 0) {
        std::memcpy(out->name.data(), raw_ + 0x1C, out->name_len);
    }
}

void DirEntryView::Store(const DirEntryModel& model)
{
    set_name_hash(model.name_hash);
    set_child_gva(model.child_gva);
    set_child_gen(model.child_gen);
    set_type(model.type);
    set_state(model.state);
    WriteName(model.name);
}

Gva PageView::page_gva() const
{
    return Gva::From(GetU64(raw_, kPageOfsGva));
}

Gva PageView::owner_gva() const
{
    return Gva::From(GetU64(raw_, kPageOfsOwnerGva));
}

uint64_t PageView::generation() const
{
    return GetU64(raw_, kPageOfsGeneration);
}

uint64_t PageView::version() const
{
    return GetU64(raw_, kPageOfsVersion);
}

uint32_t PageView::count() const
{
    return GetU32(raw_, kPageOfsCount);
}

uint32_t PageView::first_free() const
{
    return GetU32(raw_, kPageOfsFirstFree);
}

Gva PageView::next_gva() const
{
    return Gva::From(GetU64(raw_, kPageOfsNextGva));
}

Gva PageView::prev_gva() const
{
    return Gva::From(GetU64(raw_, kPageOfsPrevGva));
}

uint32_t PageView::crc() const
{
    return GetU32(raw_, kPageOfsCrc);
}

void PageView::set_page_gva(Gva v)
{
    PutU64(raw_, kPageOfsGva, v.Value());
}

void PageView::set_owner_gva(Gva v)
{
    PutU64(raw_, kPageOfsOwnerGva, v.Value());
}

void PageView::set_generation(uint64_t v)
{
    PutU64(raw_, kPageOfsGeneration, v);
}

void PageView::set_version(uint64_t v)
{
    PutU64(raw_, kPageOfsVersion, v);
}

void PageView::set_count(uint32_t v)
{
    PutU32(raw_, kPageOfsCount, v);
}

void PageView::set_first_free(uint32_t v)
{
    PutU32(raw_, kPageOfsFirstFree, v);
}

void PageView::set_next_gva(Gva v)
{
    PutU64(raw_, kPageOfsNextGva, v.Value());
}

void PageView::set_prev_gva(Gva v)
{
    PutU64(raw_, kPageOfsPrevGva, v.Value());
}

uint32_t PageView::ComputeCrc() const
{
    const uint32_t head = jsfs::Crc32c(raw_, kPageOfsCrc);
    return jsfs::Crc32c(raw_ + kPageOfsSlots, kDirPageSize - kPageOfsSlots, head);
}

bool PageView::CrcOk() const
{
    return ComputeCrc() == crc();
}

void PageView::RecomputeCrc()
{
    PutU32(raw_, kPageOfsCrc, ComputeCrc());
}

void PageView::ZeroSlots()
{
    std::memset(raw_ + kPageOfsSlots, 0, kDirPageSize - kPageOfsSlots);
}

uint8_t* PageView::slot(uint32_t index, uint64_t slot_size)
{
    return raw_ + kPageOfsSlots + index * slot_size;
}

const uint8_t* PageView::slot(uint32_t index, uint64_t slot_size) const
{
    return raw_ + kPageOfsSlots + index * slot_size;
}

uint32_t SuperblockView::magic() const
{
    return GetU32(raw_, kSuperOfsMagic);
}

uint32_t SuperblockView::format_version() const
{
    return GetU32(raw_, kSuperOfsFormatVersion);
}

uint64_t SuperblockView::fsid() const
{
    return GetU64(raw_, kSuperOfsFsid);
}

uint64_t SuperblockView::cluster_uuid() const
{
    return GetU64(raw_, kSuperOfsClusterUuid);
}

uint64_t SuperblockView::sequence() const
{
    return GetU64(raw_, kSuperOfsSequence);
}

Gva SuperblockView::root_inode_gva() const
{
    return Gva::From(GetU64(raw_, kSuperOfsRootGva));
}

uint64_t SuperblockView::root_gen() const
{
    return GetU64(raw_, kSuperOfsRootGen);
}

uint32_t SuperblockView::chunk_size() const
{
    return GetU32(raw_, kSuperOfsChunkSize);
}

uint32_t SuperblockView::slab_default() const
{
    return GetU32(raw_, kSuperOfsSlabDefault);
}

uint64_t SuperblockView::max_dram_size() const
{
    return GetU64(raw_, kSuperOfsMaxDram);
}

uint64_t SuperblockView::max_hbm_size() const
{
    return GetU64(raw_, kSuperOfsMaxHbm);
}

uint32_t SuperblockView::data_op_type() const
{
    return GetU32(raw_, kSuperOfsDataOpType);
}

uint32_t SuperblockView::world_size() const
{
    return GetU32(raw_, kSuperOfsDataOpType + 4);
}

uint64_t SuperblockView::features() const
{
    return GetU64(raw_, kSuperOfsFeatures);
}

uint64_t SuperblockView::ro_compat() const
{
    return GetU64(raw_, kSuperOfsRoCompat);
}

void SuperblockView::Store(const SuperblockData& data)
{
    PutU32(raw_, kSuperOfsMagic, kMagic);
    PutU32(raw_, kSuperOfsFormatVersion, kFormatVersion);
    PutU64(raw_, kSuperOfsFsid, data.fsid);
    PutU64(raw_, kSuperOfsClusterUuid, data.cluster_uuid);
    PutU64(raw_, kSuperOfsSequence, data.sequence);
    PutU64(raw_, kSuperOfsRootGva, data.root_inode_gva.Value());
    PutU64(raw_, kSuperOfsRootGen, data.root_gen);
    PutU32(raw_, kSuperOfsChunkSize, data.chunk_size);
    PutU32(raw_, kSuperOfsSlabDefault, data.slab_default);
    PutU64(raw_, kSuperOfsMaxDram, data.max_dram_size);
    PutU64(raw_, kSuperOfsMaxHbm, data.max_hbm_size);
    PutU32(raw_, kSuperOfsDataOpType, data.data_op_type);
    PutU32(raw_, kSuperOfsDataOpType + 4, data.world_size);
    PutU64(raw_, kSuperOfsFeatures, data.features);
    PutU64(raw_, kSuperOfsRoCompat, data.ro_compat);
    PutU32(raw_, kSuperOfsCrc, ComputeCrc());
}

void SuperblockView::Load(SuperblockData* out) const
{
    out->fsid = fsid();
    out->cluster_uuid = cluster_uuid();
    out->sequence = sequence();
    out->root_inode_gva = root_inode_gva();
    out->root_gen = root_gen();
    out->chunk_size = chunk_size();
    out->slab_default = slab_default();
    out->max_dram_size = max_dram_size();
    out->max_hbm_size = max_hbm_size();
    out->data_op_type = data_op_type();
    out->world_size = world_size();
    out->features = features();
    out->ro_compat = ro_compat();
}

uint32_t SuperblockView::ComputeCrc() const
{
    return jsfs::Crc32c(raw_, kSuperOfsCrc);
}

bool SuperblockView::CrcOk() const
{
    if (magic() != kMagic || format_version() != kFormatVersion) {
        return false;
    }
    return ComputeCrc() == GetU32(raw_, kSuperOfsCrc);
}

void SuperblockView::RecomputeCrc()
{
    PutU32(raw_, kSuperOfsCrc, ComputeCrc());
}

uint64_t HashName(std::string_view name) noexcept
{
    uint64_t hash = 1469598103934665603ull;
    for (const char c : name) {
        hash ^= static_cast<uint8_t>(c);
        hash *= 1099511628211ull;
    }
    return hash;
}

}  // namespace jsfs::meta
