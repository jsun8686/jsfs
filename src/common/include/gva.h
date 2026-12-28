#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>

namespace jsfs {

class Gva {
public:
    constexpr Gva() noexcept = default;

    static constexpr Gva From(uint64_t value) noexcept
    {
        return Gva(value);
    }

    constexpr uint64_t Value() const noexcept
    {
        return value_;
    }

    constexpr bool IsZero() const noexcept
    {
        return value_ == 0;
    }

    friend constexpr bool operator==(const Gva& a, const Gva& b) noexcept
    {
        return a.value_ == b.value_;
    }

    friend constexpr bool operator!=(const Gva& a, const Gva& b) noexcept
    {
        return a.value_ != b.value_;
    }

    friend constexpr bool operator<(const Gva& a, const Gva& b) noexcept
    {
        return a.value_ < b.value_;
    }

    friend constexpr bool operator<=(const Gva& a, const Gva& b) noexcept
    {
        return a.value_ <= b.value_;
    }

    friend constexpr bool operator>(const Gva& a, const Gva& b) noexcept
    {
        return a.value_ > b.value_;
    }

    friend constexpr bool operator>=(const Gva& a, const Gva& b) noexcept
    {
        return a.value_ >= b.value_;
    }

    friend constexpr Gva operator+(const Gva& a, uint64_t offset) noexcept
    {
        return Gva(a.value_ + offset);
    }

    friend constexpr Gva operator-(const Gva& a, uint64_t offset) noexcept
    {
        return Gva(a.value_ - offset);
    }

    friend constexpr uint64_t operator-(const Gva& a, const Gva& b) noexcept
    {
        return a.value_ - b.value_;
    }

    Gva& operator+=(uint64_t offset) noexcept
    {
        value_ += offset;
        return *this;
    }

    Gva& operator-=(uint64_t offset) noexcept
    {
        value_ -= offset;
        return *this;
    }

private:
    constexpr explicit Gva(uint64_t value) noexcept : value_(value) {}

    uint64_t value_ = 0;
};

}  // namespace jsfs

namespace std {

template <>
struct hash<jsfs::Gva> {
    size_t operator()(const jsfs::Gva& gva) const noexcept
    {
        return hash<uint64_t>{}(gva.Value());
    }
};

}  // namespace std
