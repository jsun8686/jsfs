#include "kv_lease.h"

#include <cstddef>

namespace jsfs::control {

bool KvLease::Alive(const Entry& entry, uint64_t now) const
{
    return entry.expire_ms == 0 || now < entry.expire_ms;
}

uint32_t KvLease::Get(const std::string& key, uint64_t now, std::string* out)
{
    for (const auto& item : table_) {
        if (item.first == key) {
            if (Alive(item.second, now)) {
                *out = item.second.value;
                return 0;
            }
            return 2;
        }
    }
    return 2;
}

uint32_t KvLease::Set(const std::string& key, const std::string& value)
{
    for (auto& item : table_) {
        if (item.first == key) {
            item.second.value = value;
            item.second.token = 0;
            item.second.expire_ms = 0;
            return 0;
        }
    }
    Entry entry;
    entry.value = value;
    table_.emplace_back(key, entry);
    return 0;
}

uint32_t KvLease::Cas(const std::string& key, const std::string& expect, const std::string& value,
                      uint64_t now)
{
    for (size_t i = 0; i < table_.size(); ++i) {
        if (table_[i].first != key) {
            continue;
        }
        if (!Alive(table_[i].second, now)) {
            if (!expect.empty()) {
                return 1;
            }
            if (value.empty()) {
                table_.erase(table_.begin() + static_cast<ptrdiff_t>(i));
            } else {
                table_[i].second.value = value;
                table_[i].second.token = 0;
                table_[i].second.expire_ms = 0;
            }
            return 0;
        }
        if (table_[i].second.value != expect) {
            return 1;
        }
        if (value.empty()) {
            table_.erase(table_.begin() + static_cast<ptrdiff_t>(i));
        } else {
            table_[i].second.value = value;
            table_[i].second.token = 0;
            table_[i].second.expire_ms = 0;
        }
        return 0;
    }
    if (!expect.empty()) {
        return 1;
    }
    if (!value.empty()) {
        Entry entry;
        entry.value = value;
        table_.emplace_back(key, entry);
    }
    return 0;
}

uint32_t KvLease::Lease(const std::string& key, uint32_t ttl_ms, uint64_t now,
                        const std::string& value, uint64_t* token)
{
    for (size_t i = 0; i < table_.size(); ++i) {
        if (table_[i].first == key) {
            if (Alive(table_[i].second, now)) {
                return 4;
            }
            table_.erase(table_.begin() + static_cast<ptrdiff_t>(i));
            break;
        }
    }
    Entry entry;
    entry.value = value;
    entry.token = NextToken();
    entry.expire_ms = now + ttl_ms;
    table_.emplace_back(key, entry);
    *token = entry.token;
    return 0;
}

uint32_t KvLease::Renew(const std::string& key, uint64_t token, uint32_t ttl_ms, uint64_t now)
{
    for (auto& item : table_) {
        if (item.first == key) {
            if (!Alive(item.second, now) || item.second.token != token) {
                return 1;
            }
            item.second.expire_ms = now + ttl_ms;
            return 0;
        }
    }
    return 2;
}

uint32_t KvLease::Release(const std::string& key, uint64_t token, uint64_t now)
{
    for (size_t i = 0; i < table_.size(); ++i) {
        if (table_[i].first != key) {
            continue;
        }
        if (!Alive(table_[i].second, now) || table_[i].second.token != token) {
            return 1;
        }
        table_.erase(table_.begin() + static_cast<ptrdiff_t>(i));
        return 0;
    }
    return 2;
}

uint32_t KvLease::Scan(const std::string& prefix, uint64_t now,
                       std::vector<std::pair<std::string, std::string>>* out)
{
    for (const auto& item : table_) {
        if (item.first.compare(0, prefix.size(), prefix) == 0 && Alive(item.second, now)) {
            out->emplace_back(item.first, item.second.value);
        }
    }
    return 0;
}

size_t KvLease::Sweep(uint64_t now, std::vector<std::pair<std::string, std::string>>* expired)
{
    size_t removed = 0;
    for (size_t i = 0; i < table_.size();) {
        if (table_[i].second.expire_ms != 0 && now >= table_[i].second.expire_ms) {
            if (expired != nullptr) {
                expired->emplace_back(table_[i].first, std::string());
            }
            table_.erase(table_.begin() + static_cast<ptrdiff_t>(i));
            removed += 1;
        } else {
            i += 1;
        }
    }
    return removed;
}

uint64_t KvLease::NextToken()
{
    return token_seq_++;
}

}  // namespace jsfs::control
