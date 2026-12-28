#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <utility>

namespace jsfs {

enum class Code : int32_t {
    Ok = 0,
    Estale = 1,
    EpermWrite = 2,
    Enospc = 3,
    Eio = 4,
    Etimedout = 5,
    Eagain = 6,
    Enodev = 7,
    Ebusy = 8,
    Einval = 9,
    Internal = 10,
    Eexists = 11,
    Enoent = 12,
    Enotdir = 13,
};

class Status {
public:
    Status() = default;

    static Status Ok()
    {
        return Status();
    }

    static Status Error(Code code, std::string message = std::string())
    {
        return Status(code, std::move(message));
    }

    bool IsOk() const noexcept
    {
        return code_ == Code::Ok;
    }

    bool IsError() const noexcept
    {
        return code_ != Code::Ok;
    }

    Code code() const noexcept
    {
        return code_;
    }

    const std::string& message() const noexcept
    {
        return message_;
    }

    explicit operator bool() const noexcept
    {
        return IsOk();
    }

private:
    Status(Code code, std::string message) : code_(code), message_(std::move(message)) {}

    Code code_ = Code::Ok;
    std::string message_;
};

template <typename T>
class Result {
public:
    Result(T value) : value_(std::move(value)), status_(Status::Ok()) {}

    Result(Status status) : status_(std::move(status)) {}

    bool IsOk() const noexcept
    {
        return status_.IsOk();
    }

    explicit operator bool() const noexcept
    {
        return IsOk();
    }

    const Status& status() const noexcept
    {
        return status_;
    }

    const T& value() const& noexcept
    {
        return *value_;
    }

    T& value() & noexcept
    {
        return *value_;
    }

    T&& value() && noexcept
    {
        return std::move(*value_);
    }

private:
    std::optional<T> value_;
    Status status_;
};

}  // namespace jsfs
