#include "jsfs_test.h"
#include "meta_fixture.h"

#include "dir_tree.h"
#include "extent_tree.h"
#include "repair.h"

namespace {

using namespace jsfs;
using namespace jsfs::meta;

DirEntryModel MakeEntry(const std::string& name, Gva child)
{
    DirEntryModel entry;
    entry.name = name;
    entry.child_gva = child;
    entry.child_gen = 1;
    entry.type = kRecordFile;
    return entry;
}

}  // namespace

JSFS_TEST(clean_tree_all_ok)
{
    auto env = jsfs_test::MakeMetaEnv(jsfs_test::NextFsid(), 0);
    Gva root;
    JSFS_CHECK(env.store->CreateBlock(kRecordDir, Gva(), 0755, 0, 0, &root).IsOk());
    DirTree tree(env.store.get(), env.allocator.get());
    ExtentTree extents(env.store.get(), env.allocator.get());

    Gva subdir;
    JSFS_CHECK(env.store->CreateBlock(kRecordDir, root, 0755, 0, 0, &subdir).IsOk());
    Gva file;
    JSFS_CHECK(env.store->CreateBlock(kRecordFile, root, 0644, 0, 0, &file).IsOk());
    JSFS_CHECK(tree.Insert(root, MakeEntry("subdir", subdir)).IsOk());
    JSFS_CHECK(tree.Insert(root, MakeEntry("data", file)).IsOk());

    Gva nested;
    JSFS_CHECK(env.store->CreateBlock(kRecordFile, subdir, 0644, 0, 0, &nested).IsOk());
    JSFS_CHECK(tree.Insert(subdir, MakeEntry("nested", nested)).IsOk());
    for (int i = 0; i < 70; ++i) {
        ExtentModel model;
        model.logical_start = i;
        model.chunk_count = 1;
        model.state = kExtentCommitted;
        model.data_gva = Gva::From(0x28000A00000ull + i * kChunkSize);
        model.physical_length = kChunkSize;
        JSFS_CHECK(extents.AddExtent(file, model).IsOk());
    }

    RepairReport report;
    JSFS_CHECK(RepairScan(*env.store, root, &report).IsOk());
    JSFS_CHECK_EQ(report.blocks_bad, 0ull);
    JSFS_CHECK_EQ(report.pages_bad, 0ull);
    JSFS_CHECK(report.blocks_scanned >= 4);
    JSFS_CHECK(report.pages_scanned >= 1);
}

JSFS_TEST(corrupt_page_detected)
{
    auto env = jsfs_test::MakeMetaEnv(jsfs_test::NextFsid(), 0);
    Gva root;
    JSFS_CHECK(env.store->CreateBlock(kRecordDir, Gva(), 0755, 0, 0, &root).IsOk());
    DirTree tree(env.store.get(), env.allocator.get());
    for (int i = 0; i < 60; ++i) {
        Gva child;
        JSFS_CHECK(env.store->CreateBlock(kRecordFile, root, 0644, 0, 0, &child).IsOk());
        JSFS_CHECK(tree.Insert(root, MakeEntry("n" + std::to_string(i), child)).IsOk());
    }

    MetaBuf buf;
    JSFS_CHECK(env.store->ReadBlock(root, buf.data).IsOk());
    const MetaBlockView view(buf.data);
    const Gva page = view.payload_gva();
    JSFS_CHECK(!page.IsZero());

    uint8_t page_raw[16384];
    JSFS_CHECK(env.backend->ReadRange(page, page_raw, sizeof(page_raw)).IsOk());
    page_raw[kPageOfsSlots + 8] ^= 0xFF;
    JSFS_CHECK(env.backend->WriteRange(page, page_raw, sizeof(page_raw)).IsOk());

    RepairReport report;
    JSFS_CHECK(RepairScan(*env.store, root, &report).IsOk());
    JSFS_CHECK_EQ(report.blocks_bad, 0ull);
    JSFS_CHECK_EQ(report.pages_bad, 1ull);
    JSFS_CHECK_EQ(report.bad_addresses.size(), 1ull);
    JSFS_CHECK_EQ(report.bad_addresses[0], page);

    DirEntryModel found;
    JSFS_CHECK_EQ(tree.Lookup(root, "n45", &found).code(), jsfs::Code::Eio);
}

JSFS_TEST(corrupt_metablock_detected)
{
    auto env = jsfs_test::MakeMetaEnv(jsfs_test::NextFsid(), 0);
    Gva root;
    JSFS_CHECK(env.store->CreateBlock(kRecordDir, Gva(), 0755, 0, 0, &root).IsOk());
    DirTree tree(env.store.get(), env.allocator.get());
    Gva child;
    JSFS_CHECK(env.store->CreateBlock(kRecordDir, root, 0755, 0, 0, &child).IsOk());
    JSFS_CHECK(tree.Insert(root, MakeEntry("child", child)).IsOk());

    uint8_t child_raw[4096];
    JSFS_CHECK(env.backend->ReadRange(child, child_raw, sizeof(child_raw)).IsOk());
    child_raw[kOfsMode] ^= 0x10;
    JSFS_CHECK(env.backend->WriteRange(child, child_raw, sizeof(child_raw)).IsOk());

    RepairReport report;
    JSFS_CHECK(RepairScan(*env.store, root, &report).IsOk());
    JSFS_CHECK_EQ(report.blocks_bad, 1ull);
    JSFS_CHECK_EQ(report.bad_addresses.size(), 1ull);
    JSFS_CHECK_EQ(report.bad_addresses[0], child);
}

JSFS_TEST_MAIN()
