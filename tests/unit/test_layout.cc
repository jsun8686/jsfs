#include "jsfs_test.h"

#include <cstring>

#include "layout.h"
#include "layout_codec.h"
#include "meta_access.h"

namespace {

using namespace jsfs;
using namespace jsfs::meta;

void FillBlock(MetaBlockView* view, Gva self)
{
    view->set_record_type(kRecordFile);
    view->set_self_gva(self);
    view->set_fsid(0x1234);
    view->set_generation(7);
    view->set_sequence(42);
    view->set_mode(0644);
    view->set_uid(1000);
    view->set_gid(1000);
    view->set_nlink(1);
    view->set_size(0x1122334455667788ull);
    view->set_parent_gva(self + 4096);
    view->set_version_field(9);
    view->set_payload_gva(self + 16384);
    view->set_inline_count(3);
    view->set_session_refs(2);
    view->set_writer_hint(0xA5A5);
}

}  // namespace

JSFS_TEST(layout_constants)
{
    JSFS_CHECK(kInlineExtents * kExtentRecordSize + kOfsInlinePayload <= kOfsPayloadCrc);
    JSFS_CHECK(kInlineDirEntries * kDirEntrySize + kOfsInlinePayload <= kOfsPayloadCrc);
    JSFS_CHECK(kDirSlotsPerPage * kDirEntrySize + kPageOfsSlots <= kDirPageSize);
    JSFS_CHECK(kExtentSlotsPerPage * kExtentRecordSize + kPageOfsSlots <= kDirPageSize);
    JSFS_CHECK(kNameInlineMax <= 68);
}

JSFS_TEST(metablock_view_offsets)
{
    MetaBuf buf;
    std::memset(buf.data, 0xEE, sizeof(buf.data));
    MetaBlockView view(buf.data);
    const Gva self = Gva::From(0x280000000000ull + 8192);
    FillBlock(&view, self);
    view.RecomputeCrc();

    JSFS_CHECK_EQ(jsfs::GetU32Le(buf.data + kOfsRecordType), static_cast<uint32_t>(kRecordFile));
    JSFS_CHECK_EQ(jsfs::GetU64Le(buf.data + kOfsSelfGva), self.Value());
    JSFS_CHECK_EQ(jsfs::GetU64Le(buf.data + kOfsFsid), 0x1234ull);
    JSFS_CHECK_EQ(jsfs::GetU64Le(buf.data + kOfsGeneration), 7ull);
    JSFS_CHECK_EQ(jsfs::GetU64Le(buf.data + kOfsSequence), 42ull);
    JSFS_CHECK_EQ(jsfs::GetU64Le(buf.data + kOfsSize), 0x1122334455667788ull);
    JSFS_CHECK_EQ(jsfs::GetU64Le(buf.data + kOfsVersionField), 9ull);
    JSFS_CHECK_EQ(jsfs::GetU32Le(buf.data + kOfsInlineCount), 3u);
    JSFS_CHECK_EQ(jsfs::GetU32Le(buf.data + kOfsSessionRefs), 2u);

    JSFS_CHECK(view.HeaderCrcOk());
    JSFS_CHECK(view.PayloadCrcOk());

    buf.data[kOfsUid] ^= 0x01;
    JSFS_CHECK(!view.HeaderCrcOk());
    JSFS_CHECK(view.PayloadCrcOk());
    buf.data[kOfsUid] ^= 0x01;
    buf.data[kOfsInlinePayload + 5] ^= 0xFF;
    JSFS_CHECK(view.HeaderCrcOk());
    JSFS_CHECK(!view.PayloadCrcOk());
}

JSFS_TEST(extent_record_roundtrip)
{
    uint8_t raw[64];
    std::memset(raw, 0, sizeof(raw));
    ExtentModel model;
    model.logical_start = 12;
    model.chunk_count = 5;
    model.state = kExtentAllocated;
    model.data_gva = Gva::From(0x280000002000ull);
    model.owner_rank = 3;
    model.valid_kind = kValidRange;
    model.physical_length = 10 * 1024 * 1024;
    model.block_generation = 99;
    model.valid_off = 4096;
    model.valid_len = 4096;
    ExtentRecordView(raw).Store(model);
    ExtentModel loaded;
    ExtentRecordView(raw).Load(&loaded);
    JSFS_CHECK_EQ(loaded.logical_start, model.logical_start);
    JSFS_CHECK_EQ(loaded.chunk_count, model.chunk_count);
    JSFS_CHECK_EQ(loaded.state, model.state);
    JSFS_CHECK_EQ(loaded.data_gva, model.data_gva);
    JSFS_CHECK_EQ(loaded.owner_rank, model.owner_rank);
    JSFS_CHECK_EQ(loaded.valid_kind, model.valid_kind);
    JSFS_CHECK_EQ(loaded.physical_length, model.physical_length);
    JSFS_CHECK_EQ(loaded.block_generation, model.block_generation);
    JSFS_CHECK_EQ(loaded.valid_off, model.valid_off);
    JSFS_CHECK_EQ(loaded.valid_len, model.valid_len);
}

JSFS_TEST(dir_entry_roundtrip)
{
    uint8_t raw[96];
    std::memset(raw, 0, sizeof(raw));
    DirEntryModel model;
    model.child_gva = Gva::From(0x280000004000ull);
    model.child_gen = 3;
    model.type = kRecordFile;
    model.state = DirEntryView::kSlotUsed;
    model.name = std::string(67, 'x');
    DirEntryView(raw).Store(model);
    JSFS_CHECK_EQ(DirEntryView(raw).state(), DirEntryView::kSlotUsed);

    DirEntryModel loaded;
    DirEntryView(raw).Load(&loaded);
    JSFS_CHECK_EQ(loaded.child_gva, model.child_gva);
    JSFS_CHECK_EQ(loaded.child_gen, model.child_gen);
    JSFS_CHECK_EQ(loaded.type, model.type);
    JSFS_CHECK_EQ(loaded.name, model.name);
    JSFS_CHECK_EQ(loaded.name_len, 67u);
}

JSFS_TEST(page_view_roundtrip)
{
    PageBuf page;
    std::memset(page.data, 0, sizeof(page.data));
    PageView view(page.data);
    view.set_page_gva(Gva::From(0x280000008000ull));
    view.set_owner_gva(Gva::From(0x280000004000ull));
    view.set_generation(2);
    view.set_version(15);
    view.set_count(10);
    view.set_next_gva(Gva::From(0x28000000C000ull));
    view.RecomputeCrc();
    JSFS_CHECK(view.CrcOk());

    view.set_count(11);
    JSFS_CHECK(!view.CrcOk());
    view.RecomputeCrc();
    JSFS_CHECK(view.CrcOk());

    PageView reload(page.data);
    JSFS_CHECK_EQ(reload.count(), 11u);
    JSFS_CHECK_EQ(reload.next_gva(), Gva::From(0x28000000C000ull));
}

JSFS_TEST(superblock_view_roundtrip)
{
    MetaBuf buf;
    std::memset(buf.data, 0, sizeof(buf.data));
    SuperblockData data;
    data.fsid = 0xABCD;
    data.cluster_uuid = 0x1111;
    data.sequence = 5;
    data.root_inode_gva = Gva::From(0x280000010000ull);
    data.root_gen = 1;
    data.chunk_size = static_cast<uint32_t>(kChunkSize);
    data.slab_default = 0x200000;
    data.max_dram_size = 1ull << 30;
    data.max_hbm_size = 0;
    SuperblockView(buf.data).Store(data);
    JSFS_CHECK(SuperblockView(buf.data).CrcOk());

    SuperblockData loaded;
    SuperblockView(buf.data).Load(&loaded);
    JSFS_CHECK_EQ(loaded.fsid, data.fsid);
    JSFS_CHECK_EQ(loaded.sequence, data.sequence);
    JSFS_CHECK_EQ(loaded.root_inode_gva, data.root_inode_gva);
    JSFS_CHECK_EQ(loaded.max_dram_size, data.max_dram_size);

    buf.data[kSuperOfsRootGen] ^= 0x1;
    JSFS_CHECK(!SuperblockView(buf.data).CrcOk());
}

JSFS_TEST(name_hash)
{
    JSFS_CHECK(HashName("a") != HashName("b"));
    JSFS_CHECK(HashName("abc") == HashName("abc"));
    JSFS_CHECK(HashName("abc") != HashName("abd"));
}

JSFS_TEST_MAIN()
