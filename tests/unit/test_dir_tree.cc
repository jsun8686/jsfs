#include "jsfs_test.h"
#include "meta_fixture.h"

#include <string>
#include <unordered_set>

#include "dir_tree.h"

namespace {

using namespace jsfs;
using namespace jsfs::meta;

DirEntryModel MakeEntry(const std::string& name, Gva child, uint8_t type)
{
    DirEntryModel entry;
    entry.name = name;
    entry.child_gva = child;
    entry.child_gen = 1;
    entry.type = type;
    return entry;
}

}  // namespace

JSFS_TEST(insert_lookup_inline_and_page)
{
    auto env = jsfs_test::MakeMetaEnv(jsfs_test::NextFsid(), 0);
    Gva root;
    JSFS_CHECK(env.store->CreateBlock(kRecordDir, Gva(), 0755, 0, 0, &root).IsOk());
    DirTree tree(env.store.get(), env.allocator.get());

    for (int i = 0; i < 45; ++i) {
        const std::string name = "f" + std::to_string(i);
        JSFS_CHECK(tree.Insert(root, MakeEntry(name, Gva::From(0x100000 + i), kRecordFile)).IsOk());
    }
    for (int i = 0; i < 45; ++i) {
        const std::string name = "f" + std::to_string(i);
        DirEntryModel found;
        JSFS_CHECK(tree.Lookup(root, name, &found).IsOk());
        JSFS_CHECK_EQ(found.child_gva, Gva::From(0x100000 + i));
        JSFS_CHECK_EQ(found.name, name);
    }
    DirEntryModel missing;
    JSFS_CHECK_EQ(tree.Lookup(root, "f45", &missing).code(), jsfs::Code::Enoent);
    JSFS_CHECK_EQ(tree.Lookup(root, "", &missing).code(), jsfs::Code::Einval);
}

JSFS_TEST(duplicate_insert_rejected)
{
    auto env = jsfs_test::MakeMetaEnv(jsfs_test::NextFsid(), 0);
    Gva root;
    JSFS_CHECK(env.store->CreateBlock(kRecordDir, Gva(), 0755, 0, 0, &root).IsOk());
    DirTree tree(env.store.get(), env.allocator.get());

    JSFS_CHECK(tree.Insert(root, MakeEntry("dup", Gva::From(1), kRecordFile)).IsOk());
    JSFS_CHECK_EQ(tree.Insert(root, MakeEntry("dup", Gva::From(2), kRecordFile)).code(),
                  jsfs::Code::Eexists);
    DirEntryModel found;
    JSFS_CHECK(tree.Lookup(root, "dup", &found).IsOk());
    JSFS_CHECK_EQ(found.child_gva, Gva::From(1));
}

JSFS_TEST(remove_inline_and_page)
{
    auto env = jsfs_test::MakeMetaEnv(jsfs_test::NextFsid(), 0);
    Gva root;
    JSFS_CHECK(env.store->CreateBlock(kRecordDir, Gva(), 0755, 0, 0, &root).IsOk());
    DirTree tree(env.store.get(), env.allocator.get());

    for (int i = 0; i < 45; ++i) {
        const std::string name = "e" + std::to_string(i);
        JSFS_CHECK(tree.Insert(root, MakeEntry(name, Gva::From(0x200000 + i), kRecordFile)).IsOk());
    }
    JSFS_CHECK(tree.Remove(root, "e0").IsOk());
    JSFS_CHECK(tree.Remove(root, "e44").IsOk());
    DirEntryModel found;
    JSFS_CHECK_EQ(tree.Lookup(root, "e0", &found).code(), jsfs::Code::Enoent);
    JSFS_CHECK_EQ(tree.Lookup(root, "e44", &found).code(), jsfs::Code::Enoent);
    JSFS_CHECK(tree.Lookup(root, "e1", &found).IsOk());
    JSFS_CHECK(tree.Lookup(root, "e43", &found).IsOk());
    JSFS_CHECK_EQ(tree.Remove(root, "e0").code(), jsfs::Code::Enoent);

    JSFS_CHECK(tree.Insert(root, MakeEntry("e0", Gva::From(0x300000), kRecordFile)).IsOk());
    JSFS_CHECK(tree.Lookup(root, "e0", &found).IsOk());
    JSFS_CHECK_EQ(found.child_gva, Gva::From(0x300000));
}

JSFS_TEST(readdir_pagination_and_eagain)
{
    auto env = jsfs_test::MakeMetaEnv(jsfs_test::NextFsid(), 0);
    Gva root;
    JSFS_CHECK(env.store->CreateBlock(kRecordDir, Gva(), 0755, 0, 0, &root).IsOk());
    DirTree tree(env.store.get(), env.allocator.get());

    std::unordered_set<std::string> inserted;
    for (int i = 0; i < 45; ++i) {
        const std::string name = "r" + std::to_string(i);
        inserted.insert(name);
        JSFS_CHECK(tree.Insert(root, MakeEntry(name, Gva::From(i), kRecordFile)).IsOk());
    }

    std::unordered_set<std::string> listed;
    uint64_t cookie = 0;
    uint32_t rounds = 0;
    do {
        std::vector<DirEntryModel> batch;
        uint64_t next = 0;
        JSFS_CHECK(tree.ReadDir(root, cookie, &batch, 20, &next).IsOk());
        for (const auto& entry : batch) {
            listed.insert(entry.name);
        }
        cookie = next;
        rounds += 1;
        JSFS_CHECK(rounds <= 10);
    } while (cookie != 0);
    JSFS_CHECK_EQ(listed.size(), inserted.size());
    JSFS_CHECK(listed == inserted);

    std::vector<DirEntryModel> batch;
    uint64_t next = 0;
    JSFS_CHECK(tree.ReadDir(root, 0, &batch, 20, &next).IsOk());
    JSFS_CHECK_EQ(batch.size(), 20u);
    const uint64_t stale = next;
    JSFS_CHECK(tree.Insert(root, MakeEntry("new_entry", Gva::From(0x999), kRecordFile)).IsOk());
    JSFS_CHECK_EQ(tree.ReadDir(root, stale, &batch, 20, &next).code(), jsfs::Code::Eagain);
}

JSFS_TEST(large_dir_stress)
{
    auto env = jsfs_test::MakeMetaEnv(jsfs_test::NextFsid(), 0);
    Gva root;
    JSFS_CHECK(env.store->CreateBlock(kRecordDir, Gva(), 0755, 0, 0, &root).IsOk());
    DirTree tree(env.store.get(), env.allocator.get());

    constexpr int kCount = 300;
    for (int i = 0; i < kCount; ++i) {
        const std::string name = "s" + std::to_string(i);
        JSFS_CHECK(tree.Insert(root, MakeEntry(name, Gva::From(0x500000 + i), kRecordFile)).IsOk());
    }
    for (int i = 0; i < kCount; ++i) {
        const std::string name = "s" + std::to_string(i);
        DirEntryModel found;
        JSFS_CHECK(tree.Lookup(root, name, &found).IsOk());
        JSFS_CHECK_EQ(found.child_gva, Gva::From(0x500000 + i));
    }
    for (int i = 0; i < kCount; i += 7) {
        const std::string name = "s" + std::to_string(i);
        JSFS_CHECK(tree.Remove(root, name).IsOk());
    }
    for (int i = 0; i < kCount; ++i) {
        const std::string name = "s" + std::to_string(i);
        DirEntryModel found;
        const bool removed = i % 7 == 0;
        const jsfs::Status s = tree.Lookup(root, name, &found);
        if (removed) {
            JSFS_CHECK_EQ(s.code(), jsfs::Code::Enoent);
        } else {
            JSFS_CHECK(s.IsOk());
        }
    }
}

JSFS_TEST(cross_node_sharing)
{
    const uint64_t fsid = jsfs_test::NextFsid();
    auto env0 = jsfs_test::MakeMetaEnv(fsid, 0);
    auto env1 = jsfs_test::MakeMetaEnv(fsid, 1);
    Gva root;
    JSFS_CHECK(env0.store->CreateBlock(kRecordDir, Gva(), 0755, 0, 0, &root).IsOk());

    DirTree tree0(env0.store.get(), env0.allocator.get());
    DirTree tree1(env1.store.get(), env1.allocator.get());

    for (int i = 0; i < 45; ++i) {
        const std::string name = "c" + std::to_string(i);
        JSFS_CHECK(tree0.Insert(root, MakeEntry(name, Gva::From(0x700000 + i), kRecordFile)).IsOk());
    }
    DirEntryModel remote_found;
    JSFS_CHECK(tree1.Lookup(root, "c30", &remote_found).IsOk());
    JSFS_CHECK_EQ(remote_found.child_gva, Gva::From(0x700000 + 30));

    JSFS_CHECK(tree1.Insert(root, MakeEntry("from_node1", Gva::From(0x888), kRecordDir)).IsOk());
    DirEntryModel local_found;
    JSFS_CHECK(tree0.Lookup(root, "from_node1", &local_found).IsOk());
    JSFS_CHECK_EQ(local_found.child_gva, Gva::From(0x888));
}

JSFS_TEST_MAIN()
