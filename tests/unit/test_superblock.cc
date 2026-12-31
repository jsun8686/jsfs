#include "jsfs_test.h"
#include "meta_fixture.h"

#include "superblock.h"

namespace {

using namespace jsfs;
using namespace jsfs::meta;

}  // namespace

JSFS_TEST(format_commit_load)
{
    auto env = jsfs_test::MakeMetaEnv(jsfs_test::NextFsid(), 0);
    JSFS_CHECK(env.store != nullptr);

    Gva root;
    JSFS_CHECK(env.store->CreateBlock(kRecordDir, Gva(), 0755, 0, 0, &root).IsOk());

    SuperblockData data;
    data.fsid = env.store->fsid();
    data.cluster_uuid = 7;
    data.root_inode_gva = root;
    data.root_gen = 1;
    data.chunk_size = static_cast<uint32_t>(kChunkSize);
    data.slab_default = 0x200000;
    data.max_dram_size = 64ull * 1024 * 1024;

    pool::GvaInfo slice;
    JSFS_CHECK(env.backend->Allocate(2ull * 1024 * 1024, pool::Media::HOST, &slice).IsOk());
    const SuperblockLocation loc{slice.gva, slice.gva + 0x1000};

    SuperblockData out;
    JSFS_CHECK(SuperblockFormat(*env.store, data, loc, &out).IsOk());
    JSFS_CHECK_EQ(out.sequence, 1ull);
    SuperblockData loaded;
    JSFS_CHECK(SuperblockLoad(*env.store, loc, &loaded).IsOk());
    JSFS_CHECK_EQ(loaded.sequence, 1ull);
    JSFS_CHECK_EQ(loaded.root_inode_gva, root);

    SuperblockData committed = out;
    JSFS_CHECK(SuperblockCommit(*env.store, loc, &committed).IsOk());
    JSFS_CHECK_EQ(committed.sequence, 2ull);
    JSFS_CHECK(SuperblockLoad(*env.store, loc, &loaded).IsOk());
    JSFS_CHECK_EQ(loaded.sequence, 2ull);

    JSFS_CHECK(SuperblockCommit(*env.store, loc, &committed).IsOk());
    JSFS_CHECK_EQ(committed.sequence, 3ull);
    JSFS_CHECK(SuperblockLoad(*env.store, loc, &loaded).IsOk());
    JSFS_CHECK_EQ(loaded.sequence, 3ull);
    JSFS_CHECK_EQ(loaded.root_inode_gva, root);
}

JSFS_TEST(torn_write_falls_back)
{
    auto env = jsfs_test::MakeMetaEnv(jsfs_test::NextFsid(), 0);
    Gva root;
    JSFS_CHECK(env.store->CreateBlock(kRecordDir, Gva(), 0755, 0, 0, &root).IsOk());

    SuperblockData data;
    data.fsid = env.store->fsid();
    data.root_inode_gva = root;
    data.chunk_size = static_cast<uint32_t>(kChunkSize);

    pool::GvaInfo slice;
    JSFS_CHECK(env.backend->Allocate(2ull * 1024 * 1024, pool::Media::HOST, &slice).IsOk());
    const SuperblockLocation loc{slice.gva, slice.gva + 0x1000};

    SuperblockData committed;
    JSFS_CHECK(SuperblockFormat(*env.store, data, loc, &committed).IsOk());
    JSFS_CHECK(SuperblockCommit(*env.store, loc, &committed).IsOk());
    JSFS_CHECK(SuperblockCommit(*env.store, loc, &committed).IsOk());
    JSFS_CHECK_EQ(committed.sequence, 3ull);

    uint8_t raw_b[4096];
    JSFS_CHECK(env.backend->ReadRange(loc.record_b, raw_b, sizeof(raw_b)).IsOk());
    raw_b[kSuperOfsRootGen] ^= 0x7;
    JSFS_CHECK(env.backend->WriteRange(loc.record_b, raw_b, sizeof(raw_b)).IsOk());

    SuperblockData loaded;
    JSFS_CHECK(SuperblockLoad(*env.store, loc, &loaded).IsOk());
    JSFS_CHECK_EQ(loaded.sequence, 3ull);
    JSFS_CHECK_EQ(loaded.root_inode_gva, root);

    uint8_t raw_a[4096];
    JSFS_CHECK(env.backend->ReadRange(loc.record_a, raw_a, sizeof(raw_a)).IsOk());
    raw_a[kSuperOfsRootGva] ^= 0x7;
    JSFS_CHECK(env.backend->WriteRange(loc.record_a, raw_a, sizeof(raw_a)).IsOk());

    JSFS_CHECK_EQ(SuperblockLoad(*env.store, loc, &loaded).code(), jsfs::Code::Eio);
}

JSFS_TEST_MAIN()
