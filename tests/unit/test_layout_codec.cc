#include "jsfs_test.h"

#include <cstdint>
#include <cstring>
#include <string>

#include "layout_codec.h"

namespace {

using jsfs::Crc32c;
using jsfs::GetU16Le;
using jsfs::GetU32Le;
using jsfs::GetU64Le;
using jsfs::PutU16Le;
using jsfs::PutU32Le;
using jsfs::PutU64Le;

}  // namespace

JSFS_TEST(u16_roundtrip)
{
    alignas(8) uint8_t buf[16];
    std::memset(buf, 0xEE, sizeof(buf));
    PutU16Le(buf + 3, 0xA55A);
    JSFS_CHECK_EQ(buf[3], 0x5A);
    JSFS_CHECK_EQ(buf[4], 0xA5);
    JSFS_CHECK_EQ(buf[2], 0xEE);
    JSFS_CHECK_EQ(buf[5], 0xEE);
    JSFS_CHECK_EQ(GetU16Le(buf + 3), 0xA55A);
}

JSFS_TEST(u32_roundtrip)
{
    alignas(8) uint8_t buf[16];
    std::memset(buf, 0x00, sizeof(buf));
    PutU32Le(buf + 5, 0x11223344u);
    JSFS_CHECK_EQ(buf[5], 0x44);
    JSFS_CHECK_EQ(buf[6], 0x33);
    JSFS_CHECK_EQ(buf[7], 0x22);
    JSFS_CHECK_EQ(buf[8], 0x11);
    JSFS_CHECK_EQ(GetU32Le(buf + 5), 0x11223344u);
}

JSFS_TEST(u64_roundtrip)
{
    alignas(8) uint8_t buf[16];
    std::memset(buf, 0x00, sizeof(buf));
    const uint64_t value = 0x0102030405060708ull;
    PutU64Le(buf + 1, value);
    JSFS_CHECK_EQ(buf[1], 0x08);
    JSFS_CHECK_EQ(buf[8], 0x01);
    JSFS_CHECK_EQ(GetU64Le(buf + 1), value);
}

JSFS_TEST(crc32c_canonical_vector)
{
    const std::string input = "123456789";
    JSFS_CHECK_EQ(Crc32c(input.data(), input.size()), 0xE3069283u);
}

JSFS_TEST(crc32c_empty_is_seed)
{
    const uint32_t seed = 0xDEADBEEFu;
    JSFS_CHECK_EQ(Crc32c(nullptr, 0, seed), seed);
    JSFS_CHECK_EQ(Crc32c("x", 0, 0), 0u);
}

JSFS_TEST(crc32c_incremental_matches_oneshot)
{
    const std::string part_a = "GVAFS-pool-meta-";
    const std::string part_b = "block-4KiB-crc32c";
    const std::string whole = part_a + part_b;
    const uint32_t chained = Crc32c(part_b.data(), part_b.size(), Crc32c(part_a.data(), part_a.size()));
    const uint32_t oneshot = Crc32c(whole.data(), whole.size());
    JSFS_CHECK_EQ(chained, oneshot);
}

JSFS_TEST(crc32c_length_sensitive)
{
    const std::string input = "abcdefghijklmnopqrstuvwxyz";
    const uint32_t full = Crc32c(input.data(), input.size());
    const uint32_t short_one = Crc32c(input.data(), input.size() - 1);
    JSFS_CHECK(full != short_one);
}

JSFS_TEST_MAIN()
