#pragma once

#include <cstdarg>
#include <cstdio>

namespace jsfs {

enum class LogLevel : int { kDebug = 0, kInfo = 1, kWarn = 2, kError = 3 };

inline LogLevel& MinLogLevel()
{
    static LogLevel level = LogLevel::kInfo;
    return level;
}

inline void Logf(LogLevel level, const char* tag, const char* fmt, ...)
{
    if (level < MinLogLevel()) {
        return;
    }
    static const char* kLevelNames[] = {"DBG", "INF", "WRN", "ERR"};
    std::fprintf(stderr, "[jsfs][%s][%s] ", kLevelNames[static_cast<int>(level)], tag);
    va_list args;
    va_start(args, fmt);
    std::vfprintf(stderr, fmt, args);
    va_end(args);
    std::fputc('\n', stderr);
}

}  // namespace jsfs

#define JSFS_LOG_DEBUG(tag, ...) ::jsfs::Logf(::jsfs::LogLevel::kDebug, tag, __VA_ARGS__)
#define JSFS_LOG_INFO(tag, ...) ::jsfs::Logf(::jsfs::LogLevel::kInfo, tag, __VA_ARGS__)
#define JSFS_LOG_WARN(tag, ...) ::jsfs::Logf(::jsfs::LogLevel::kWarn, tag, __VA_ARGS__)
#define JSFS_LOG_ERROR(tag, ...) ::jsfs::Logf(::jsfs::LogLevel::kError, tag, __VA_ARGS__)
