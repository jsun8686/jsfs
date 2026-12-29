#pragma once

#include <cstdint>
#include <vector>

namespace jsfs::pool {

namespace proto {

constexpr uint32_t kOk = 0;
constexpr uint32_t kExists = 1;
constexpr uint32_t kNoent = 2;
constexpr uint32_t kBusy = 3;
constexpr uint32_t kStale = 4;
constexpr uint32_t kNospc = 5;
constexpr uint32_t kInval = 6;
constexpr uint32_t kError = 7;

constexpr uint32_t kMediaHost = 0;
constexpr uint32_t kMediaDevice = 1;

constexpr int32_t kAutoRank = -1;

}  // namespace proto

}  // namespace jsfs::pool
