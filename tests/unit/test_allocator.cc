#include "jsfs_test.h"
#include "meta_fixture.h"

#include "allocator.h"

namespace {

using jsfs::Gva;
using jsfs::meta::MetaAllocator;

}  // namespace

JSFS_TEST(block_alloc_and_slice_growth)
{
    auto env = jsfs_test::MakeMetaEnv(jsfs_test::NextFsid(), 0);
    MetaAllocator& alloc = *env.allocator;

    Gva first;
    JSFS_CHECK(alloc.AllocBlock(4096, &first).IsOk());
    JSFS_CHECK_EQ(first.Value() % 4096, 0ull);

    Gva big;
    JSFS_CHECK(alloc.AllocBlock(16384, &big).IsOk());
    JSFS_CHECK_EQ(big.Value() % 16384, 0ull);
    JSFS_CHECK(big != first);

    for (int i = 0; i < 510; ++i) {
        Gva gva;
        JSFS_CHECK(alloc.AllocBlock(4096, &gva).IsOk());
    }
    const uint64_t slices_before = alloc.slice_count();
    Gva overflow;
    JSFS_CHECK(alloc.AllocBlock(4096, &overflow).IsOk());
    JSFS_CHECK(alloc.slice_count() >= slices_before);

    JSFS_CHECK_EQ(alloc.AllocBlock(3000, &overflow).code(), jsfs::Code::Einval);
    JSFS_CHECK_EQ(alloc.AllocBlock(0, &overflow).code(), jsfs::Code::Einval);
}

JSFS_TEST(quarantine_ttl_and_reuse)
{
    auto env = jsfs_test::MakeMetaEnv(jsfs_test::NextFsid(), 0);
    MetaAllocator& alloc = *env.allocator;

    Gva block;
    JSFS_CHECK(alloc.AllocBlock(4096, &block).IsOk());
    JSFS_CHECK(alloc.Free(block, 4096, 100, 0).IsOk());
    JSFS_CHECK_EQ(alloc.quarantined_count(), 1ull);

    Gva other;
    JSFS_CHECK(alloc.AllocBlock(4096, &other).IsOk());
    JSFS_CHECK(other != block);

    alloc.Tick(50);
    JSFS_CHECK_EQ(alloc.quarantined_count(), 1ull);
    Gva another;
    JSFS_CHECK(alloc.AllocBlock(4096, &another).IsOk());
    JSFS_CHECK(another != block);

    alloc.Tick(100);
    JSFS_CHECK_EQ(alloc.quarantined_count(), 0ull);
    JSFS_CHECK_EQ(alloc.free_count(), 1ull);
    Gva reused;
    JSFS_CHECK(alloc.AllocBlock(4096, &reused).IsOk());
    JSFS_CHECK_EQ(reused, block);
}

JSFS_TEST(permanent_quarantine_no_reuse)
{
    auto env = jsfs_test::MakeMetaEnv(jsfs_test::NextFsid(), 0);
    MetaAllocator& alloc = *env.allocator;

    Gva inode_block;
    JSFS_CHECK(alloc.AllocBlock(4096, &inode_block).IsOk());
    JSFS_CHECK(alloc.Free(inode_block, 4096, MetaAllocator::kPermanent, 0).IsOk());

    alloc.Tick(1ull << 40);
    JSFS_CHECK_EQ(alloc.quarantined_count(), 1ull);
    JSFS_CHECK_EQ(alloc.free_count(), 0ull);

    Gva fresh;
    JSFS_CHECK(alloc.AllocBlock(4096, &fresh).IsOk());
    JSFS_CHECK(fresh != inode_block);
}

JSFS_TEST(data_alloc_and_reuse)
{
    auto env = jsfs_test::MakeMetaEnv(jsfs_test::NextFsid(), 0);
    MetaAllocator& alloc = *env.allocator;

    jsfs::pool::GvaInfo data;
    JSFS_CHECK(alloc.AllocData(3 * MetaAllocator::kSliceSize, &data).IsOk());
    JSFS_CHECK_EQ(data.size, 3ull * MetaAllocator::kSliceSize);
    JSFS_CHECK_EQ(data.gva.Value() % MetaAllocator::kSliceSize, 0ull);

    JSFS_CHECK(alloc.Free(data.gva, data.size, 50, 0).IsOk());
    alloc.Tick(50);
    jsfs::pool::GvaInfo reused;
    JSFS_CHECK(alloc.AllocData(3 * MetaAllocator::kSliceSize, &reused).IsOk());
    JSFS_CHECK_EQ(reused.gva, data.gva);
}

JSFS_TEST_MAIN()
