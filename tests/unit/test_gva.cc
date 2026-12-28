#include "jsfs_test.h"

#include <cstdint>
#include <unordered_set>

#include "gva.h"

namespace {

using jsfs::Gva;

}  // namespace

JSFS_TEST(basics)
{
    const Gva zero;
    JSFS_CHECK(zero.IsZero());
    JSFS_CHECK_EQ(zero.Value(), 0u);

    const Gva a = Gva::From(0x280000000000ull);
    JSFS_CHECK(!a.IsZero());
    JSFS_CHECK_EQ(a.Value(), 0x280000000000ull);

    const Gva b = Gva::From(0x280000000000ull);
    JSFS_CHECK(a == b);
    JSFS_CHECK(!(a != b));
    JSFS_CHECK(!(a < b));
    JSFS_CHECK(a <= b);
    JSFS_CHECK(a >= b);
}

JSFS_TEST(ordering)
{
    const Gva low = Gva::From(0x100000000000ull);
    const Gva high = Gva::From(0x280000000000ull);
    JSFS_CHECK(low < high);
    JSFS_CHECK(high > low);
    JSFS_CHECK(low != high);
}

JSFS_TEST(arithmetic)
{
    const Gva base = Gva::From(0x280000000000ull);
    const Gva offset = base + (2ull << 20);
    JSFS_CHECK_EQ(offset.Value(), 0x280000000000ull + (2ull << 20));
    JSFS_CHECK_EQ(offset - (2ull << 20), base);
    JSFS_CHECK_EQ(offset - base, 2ull << 20);

    Gva mutable_gva = base;
    mutable_gva += 4096;
    JSFS_CHECK_EQ(mutable_gva.Value(), base.Value() + 4096);
    mutable_gva -= 4096;
    JSFS_CHECK_EQ(mutable_gva.Value(), base.Value());
}

JSFS_TEST(hash_usable)
{
    const std::unordered_set<Gva> gvas{Gva::From(1), Gva::From(2), Gva::From(1)};
    JSFS_CHECK_EQ(gvas.size(), 2u);
    JSFS_CHECK(gvas.count(Gva::From(2)) == 1u);
}

JSFS_TEST_MAIN()
