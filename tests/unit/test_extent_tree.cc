#include "jsfs_test.h"
#include "meta_fixture.h"

#include "extent_tree.h"

namespace {

using namespace jsfs;
using namespace jsfs::meta;

ExtentModel MakeExtent(uint64_t logical_start, uint32_t chunks, Gva data_gva)
{
    ExtentModel model;
    model.logical_start = logical_start;
    model.chunk_count = chunks;
    model.state = kExtentAllocated;
    model.data_gva = data_gva;
    model.owner_rank = 0;
    model.valid_kind = kValidRange;
    model.physical_length = chunks * kChunkSize;
    model.block_generation = 1;
    model.valid_off = 0;
    model.valid_len = 0;
    return model;
}

}  // namespace

JSFS_TEST(inline_and_overflow)
{
    auto env = jsfs_test::MakeMetaEnv(jsfs_test::NextFsid(), 0);
    Gva file;
    JSFS_CHECK(env.store->CreateBlock(kRecordFile, Gva(), 0644, 0, 0, &file).IsOk());
    ExtentTree tree(env.store.get(), env.allocator.get());

    constexpr int kCount = 70;
    for (int i = kCount - 1; i >= 0; --i) {
        JSFS_CHECK(tree.AddExtent(file, MakeExtent(i, 1, Gva::From(0x28000100000ull + i * kChunkSize)))
                       .IsOk());
    }
    std::vector<ExtentModel> plan;
    JSFS_CHECK(tree.LoadPlan(file, &plan).IsOk());
    JSFS_CHECK_EQ(plan.size(), kCount);
    for (int i = 0; i < kCount; ++i) {
        JSFS_CHECK_EQ(plan[i].logical_start, static_cast<uint64_t>(i));
        JSFS_CHECK_EQ(plan[i].state, static_cast<uint32_t>(kExtentAllocated));
    }
}

JSFS_TEST(commit_valid)
{
    auto env = jsfs_test::MakeMetaEnv(jsfs_test::NextFsid(), 0);
    Gva file;
    JSFS_CHECK(env.store->CreateBlock(kRecordFile, Gva(), 0644, 0, 0, &file).IsOk());
    ExtentTree tree(env.store.get(), env.allocator.get());

    constexpr int kCount = 70;
    for (int i = 0; i < kCount; ++i) {
        JSFS_CHECK(tree.AddExtent(file, MakeExtent(i, 1, Gva::From(0x28000200000ull + i * kChunkSize)))
                       .IsOk());
    }
    const uint64_t size = kCount * kChunkSize;
    JSFS_CHECK(tree.CommitValid(file, size, 777).IsOk());

    std::vector<ExtentModel> plan;
    JSFS_CHECK(tree.LoadPlan(file, &plan).IsOk());
    for (const auto& extent : plan) {
        JSFS_CHECK_EQ(extent.state, static_cast<uint32_t>(kExtentCommitted));
    }
    MetaBuf buf;
    JSFS_CHECK(env.store->ReadBlock(file, buf.data).IsOk());
    const MetaBlockView view(buf.data);
    JSFS_CHECK_EQ(view.size(), size);
    JSFS_CHECK_EQ(view.mtime(), 777ull);
    JSFS_CHECK_EQ(view.version_field(), kCount + 2ull);

    JSFS_CHECK(tree.AddExtent(file, MakeExtent(kCount, 4, Gva::From(0x28000F00000ull))).IsOk());
    std::vector<ExtentModel> after;
    JSFS_CHECK(tree.LoadPlan(file, &after).IsOk());
    JSFS_CHECK_EQ(after.size(), kCount + 1u);
    JSFS_CHECK_EQ(after.back().state, static_cast<uint32_t>(kExtentAllocated));
}

JSFS_TEST(truncate)
{
    auto env = jsfs_test::MakeMetaEnv(jsfs_test::NextFsid(), 0);
    Gva file;
    JSFS_CHECK(env.store->CreateBlock(kRecordFile, Gva(), 0644, 0, 0, &file).IsOk());
    ExtentTree tree(env.store.get(), env.allocator.get());

    constexpr int kCount = 70;
    for (int i = 0; i < kCount; ++i) {
        JSFS_CHECK(tree.AddExtent(file, MakeExtent(i, 1, Gva::From(0x28000300000ull + i * kChunkSize)))
                       .IsOk());
    }
    tree.CommitValid(file, kCount * kChunkSize, 1);

    std::vector<std::pair<Gva, uint64_t>> freed;
    const uint64_t new_size = 30 * kChunkSize + 1024;
    JSFS_CHECK(tree.Truncate(file, new_size, 99, &freed).IsOk());
    JSFS_CHECK_EQ(freed.size(), 39u);

    std::vector<ExtentModel> plan;
    JSFS_CHECK(tree.LoadPlan(file, &plan).IsOk());
    uint64_t committed = 0;
    uint64_t deleting = 0;
    for (const auto& extent : plan) {
        if (extent.state == kExtentDeleting) {
            deleting += 1;
        } else {
            committed += 1;
            JSFS_CHECK(extent.logical_start < 31);
        }
    }
    JSFS_CHECK_EQ(committed, 31u);
    JSFS_CHECK_EQ(deleting, 39u);
    JSFS_CHECK_EQ(plan[30].chunk_count, 1u);

    MetaBuf buf;
    JSFS_CHECK(env.store->ReadBlock(file, buf.data).IsOk());
    const MetaBlockView view(buf.data);
    JSFS_CHECK_EQ(view.size(), new_size);
}

JSFS_TEST(cross_node_load_plan)
{
    const uint64_t fsid = jsfs_test::NextFsid();
    auto env0 = jsfs_test::MakeMetaEnv(fsid, 0);
    auto env1 = jsfs_test::MakeMetaEnv(fsid, 1);
    Gva file;
    JSFS_CHECK(env0.store->CreateBlock(kRecordFile, Gva(), 0644, 0, 0, &file).IsOk());

    ExtentTree tree0(env0.store.get(), env0.allocator.get());
    for (int i = 0; i < 70; ++i) {
        JSFS_CHECK(tree0.AddExtent(file, MakeExtent(i, 1, Gva::From(0x28000400000ull + i * kChunkSize)))
                       .IsOk());
    }
    ExtentTree tree1(env1.store.get(), env1.allocator.get());
    std::vector<ExtentModel> plan;
    JSFS_CHECK(tree1.LoadPlan(file, &plan).IsOk());
    JSFS_CHECK_EQ(plan.size(), 70u);
    JSFS_CHECK_EQ(plan.front().logical_start, 0ull);
    JSFS_CHECK_EQ(plan.back().logical_start, 69ull);
}

JSFS_TEST_MAIN()
