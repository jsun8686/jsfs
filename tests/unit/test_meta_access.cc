#include "jsfs_test.h"
#include "meta_fixture.h"

#include <cstring>

#include "layout.h"

namespace {

using namespace jsfs;
using namespace jsfs::meta;

}  // namespace

JSFS_TEST(create_and_read_local_remote)
{
    const uint64_t fsid = jsfs_test::NextFsid();
    auto env0 = jsfs_test::MakeMetaEnv(fsid, 0);
    auto env1 = jsfs_test::MakeMetaEnv(fsid, 1);
    JSFS_CHECK(env0.store != nullptr);
    JSFS_CHECK(env1.store != nullptr);

    Gva block;
    JSFS_CHECK(env0.store->CreateBlock(kRecordFile, Gva::From(0x1000), 0644, 1000, 100, &block).IsOk());
    JSFS_CHECK(!block.IsZero());

    MetaBuf local;
    MetaBuf remote;
    JSFS_CHECK(env0.store->ReadBlock(block, local.data).IsOk());
    JSFS_CHECK(env1.store->ReadBlock(block, remote.data).IsOk());
    JSFS_CHECK(std::memcmp(local.data, remote.data, sizeof(local.data)) == 0);

    const MetaBlockView view(remote.data);
    JSFS_CHECK_EQ(view.magic(), kMagic);
    JSFS_CHECK_EQ(view.record_type(), static_cast<uint32_t>(kRecordFile));
    JSFS_CHECK_EQ(view.self_gva(), block);
    JSFS_CHECK_EQ(view.fsid(), fsid);
    JSFS_CHECK_EQ(view.generation(), 1ull);
    JSFS_CHECK_EQ(view.sequence(), 1ull);
    JSFS_CHECK_EQ(view.mode(), 0644u);
    JSFS_CHECK_EQ(view.uid(), 1000u);
    JSFS_CHECK_EQ(view.gid(), 100u);
    JSFS_CHECK(view.HeaderCrcOk());
}

JSFS_TEST(probe_head_both_nodes)
{
    const uint64_t fsid = jsfs_test::NextFsid();
    auto env0 = jsfs_test::MakeMetaEnv(fsid, 0);
    auto env1 = jsfs_test::MakeMetaEnv(fsid, 1);

    Gva block;
    JSFS_CHECK(env0.store->CreateBlock(kRecordDir, Gva(), 0755, 0, 0, &block).IsOk());

    BlockHead head0;
    BlockHead head1;
    bool crc0 = true;
    bool crc1 = true;
    JSFS_CHECK(env0.store->ProbeHead(block, &head0, &crc0).IsOk());
    JSFS_CHECK(env1.store->ProbeHead(block, &head1, &crc1).IsOk());
    JSFS_CHECK(crc0);
    JSFS_CHECK(crc1);
    JSFS_CHECK_EQ(head0.generation, head1.generation);
    JSFS_CHECK_EQ(head0.sequence, head1.sequence);
    JSFS_CHECK_EQ(head0.version_field, head1.version_field);
    JSFS_CHECK_EQ(head0.version_field, 1ull);
}

JSFS_TEST(remote_write_visible_locally)
{
    const uint64_t fsid = jsfs_test::NextFsid();
    auto env0 = jsfs_test::MakeMetaEnv(fsid, 0);
    auto env1 = jsfs_test::MakeMetaEnv(fsid, 1);

    Gva block;
    JSFS_CHECK(env0.store->CreateBlock(kRecordFile, Gva(), 0600, 0, 0, &block).IsOk());

    MetaBuf buf;
    JSFS_CHECK(env1.store->ReadBlock(block, buf.data).IsOk());
    MetaBlockView view(buf.data);
    view.set_mtime(12345);
    view.set_sequence(view.sequence() + 1);
    view.set_size(4096);
    view.RecomputeCrc();
    JSFS_CHECK(env1.store->WriteBlock(block, buf.data).IsOk());

    MetaBuf reread;
    JSFS_CHECK(env0.store->ReadBlock(block, reread.data).IsOk());
    const MetaBlockView updated(reread.data);
    JSFS_CHECK_EQ(updated.sequence(), 2ull);
    JSFS_CHECK_EQ(updated.mtime(), 12345ull);
    JSFS_CHECK_EQ(updated.size(), 4096ull);
    JSFS_CHECK(updated.HeaderCrcOk());
}

JSFS_TEST(torn_write_detected_by_probe)
{
    const uint64_t fsid = jsfs_test::NextFsid();
    auto env0 = jsfs_test::MakeMetaEnv(fsid, 0);
    auto env1 = jsfs_test::MakeMetaEnv(fsid, 1);

    Gva block;
    JSFS_CHECK(env0.store->CreateBlock(kRecordFile, Gva(), 0600, 0, 0, &block).IsOk());

    uint8_t raw[4096];
    JSFS_CHECK(env0.backend->ReadRange(block, raw, sizeof(raw)).IsOk());
    raw[kOfsMode] ^= 0x40;
    JSFS_CHECK(env0.backend->WriteRange(block, raw, sizeof(raw)).IsOk());

    BlockHead head;
    bool crc_ok = true;
    JSFS_CHECK(env1.store->ProbeHead(block, &head, &crc_ok).IsOk());
    JSFS_CHECK(!crc_ok);
}

JSFS_TEST_MAIN()
