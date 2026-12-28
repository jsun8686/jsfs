#pragma once

#include <cstddef>
#include <cstdint>

namespace jsfs {

void PutU16Le(void* dst, uint16_t value) noexcept;
void PutU32Le(void* dst, uint32_t value) noexcept;
void PutU64Le(void* dst, uint64_t value) noexcept;

uint16_t GetU16Le(const void* src) noexcept;
uint32_t GetU32Le(const void* src) noexcept;
uint64_t GetU64Le(const void* src) noexcept;

uint32_t Crc32c(const void* data, size_t size, uint32_t seed = 0) noexcept;

}  // namespace jsfs
