#include "layout_codec.h"

#include <array>
#include <cstring>

namespace jsfs {

namespace {

std::array<uint32_t, 256> BuildCrc32cTable()
{
    std::array<uint32_t, 256> table{};
    constexpr uint32_t kReflectedPoly = 0x82F63B78u;
    for (uint32_t i = 0; i < 256; ++i) {
        uint32_t crc = i;
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1) ^ (kReflectedPoly & (0u - (crc & 1u)));
        }
        table[i] = crc;
    }
    return table;
}

const std::array<uint32_t, 256>& Crc32cTable()
{
    static const std::array<uint32_t, 256> kTable = BuildCrc32cTable();
    return kTable;
}

}  // namespace

void PutU16Le(void* dst, uint16_t value) noexcept
{
    auto* bytes = static_cast<uint8_t*>(dst);
    bytes[0] = static_cast<uint8_t>(value & 0xFFu);
    bytes[1] = static_cast<uint8_t>((value >> 8) & 0xFFu);
}

void PutU32Le(void* dst, uint32_t value) noexcept
{
    auto* bytes = static_cast<uint8_t*>(dst);
    bytes[0] = static_cast<uint8_t>(value & 0xFFu);
    bytes[1] = static_cast<uint8_t>((value >> 8) & 0xFFu);
    bytes[2] = static_cast<uint8_t>((value >> 16) & 0xFFu);
    bytes[3] = static_cast<uint8_t>((value >> 24) & 0xFFu);
}

void PutU64Le(void* dst, uint64_t value) noexcept
{
    auto* bytes = static_cast<uint8_t*>(dst);
    for (int i = 0; i < 8; ++i) {
        bytes[i] = static_cast<uint8_t>((value >> (8 * i)) & 0xFFu);
    }
}

uint16_t GetU16Le(const void* src) noexcept
{
    const auto* bytes = static_cast<const uint8_t*>(src);
    return static_cast<uint16_t>(bytes[0]) | (static_cast<uint16_t>(bytes[1]) << 8);
}

uint32_t GetU32Le(const void* src) noexcept
{
    const auto* bytes = static_cast<const uint8_t*>(src);
    return static_cast<uint32_t>(bytes[0]) | (static_cast<uint32_t>(bytes[1]) << 8) |
           (static_cast<uint32_t>(bytes[2]) << 16) | (static_cast<uint32_t>(bytes[3]) << 24);
}

uint64_t GetU64Le(const void* src) noexcept
{
    const auto* bytes = static_cast<const uint8_t*>(src);
    uint64_t value = 0;
    for (int i = 0; i < 8; ++i) {
        value |= static_cast<uint64_t>(bytes[i]) << (8 * i);
    }
    return value;
}

uint32_t Crc32c(const void* data, size_t size, uint32_t seed) noexcept
{
    const auto* bytes = static_cast<const uint8_t*>(data);
    const auto& table = Crc32cTable();
    uint32_t crc = ~seed;
    for (size_t i = 0; i < size; ++i) {
        crc = table[(crc ^ bytes[i]) & 0xFFu] ^ (crc >> 8);
    }
    return ~crc;
}

}  // namespace jsfs
