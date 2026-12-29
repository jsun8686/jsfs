#include "eid_conf.h"

#include <cctype>
#include <cstdio>

namespace jsfs::pool {

namespace {

constexpr size_t kEidLen = 16;

bool HexDigit(char c, int32_t* value)
{
    if (c >= '0' && c <= '9') {
        *value = c - '0';
        return true;
    }
    if (c >= 'a' && c <= 'f') {
        *value = c - 'a' + 10;
        return true;
    }
    if (c >= 'A' && c <= 'F') {
        *value = c - 'A' + 10;
        return true;
    }
    return false;
}

Status ParseEidHex(const std::string& hex, std::vector<uint8_t>* eid)
{
    if (hex.size() != kEidLen * 2) {
        return Status::Error(Code::Einval, "eid hex length invalid");
    }
    for (size_t i = 0; i < kEidLen; ++i) {
        int32_t hi = 0;
        int32_t lo = 0;
        if (!HexDigit(hex[2 * i], &hi) || !HexDigit(hex[2 * i + 1], &lo)) {
            return Status::Error(Code::Einval, "eid hex char invalid");
        }
        (*eid)[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    return Status::Ok();
}

Status ParseFlatText(const std::string& text, uint32_t world,
                     std::vector<std::vector<uint8_t>>* out)
{
    std::vector<std::vector<uint8_t>> eids;
    size_t pos = 0;
    while (pos < text.size() && eids.size() < world) {
        size_t end = text.find('\n', pos);
        if (end == std::string::npos) {
            end = text.size();
        }
        std::string line = text.substr(pos, end - pos);
        pos = end + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' ||
                                 line.back() == '\t')) {
            line.pop_back();
        }
        if (line.empty()) {
            continue;
        }
        std::string hex;
        for (char c : line) {
            if (c == ' ' || c == '\t') {
                continue;
            }
            int32_t value = 0;
            if (!HexDigit(c, &value)) {
                return Status::Error(Code::Einval, "eid conf line malformed");
            }
            hex.push_back(c);
        }
        std::vector<uint8_t> eid(kEidLen, 0);
        Status s = ParseEidHex(hex, &eid);
        if (s.IsError()) {
            return s;
        }
        eids.push_back(std::move(eid));
    }
    if (eids.size() < world) {
        return Status::Error(Code::Einval, "eid conf entries fewer than world");
    }
    *out = std::move(eids);
    return Status::Ok();
}

size_t SkipBlank(const std::string& text, size_t pos)
{
    while (pos < text.size() &&
           std::isspace(static_cast<unsigned char>(text[pos])) != 0) {
        pos += 1;
    }
    return pos;
}

Status ParseRootInfoJson(const std::string& text, uint32_t world,
                         std::vector<std::vector<uint8_t>>* out)
{
    const std::string dev_key = "\"device_id\"";
    std::vector<std::vector<uint8_t>> eids;
    size_t pos = 0;
    while (eids.size() < world) {
        const size_t entry = text.find(dev_key, pos);
        if (entry == std::string::npos) {
            break;
        }
        const size_t colon = text.find(':', entry + dev_key.size());
        if (colon == std::string::npos) {
            break;
        }
        size_t v = SkipBlank(text, colon + 1);
        uint64_t device_id = 0;
        bool valid = false;
        while (v < text.size() &&
               std::isdigit(static_cast<unsigned char>(text[v])) != 0) {
            device_id = device_id * 10 + static_cast<uint64_t>(text[v] - '0');
            valid = true;
            v += 1;
        }
        if (!valid) {
            pos = colon;
            continue;
        }
        const size_t next = text.find(dev_key, v);
        const size_t block_end = next == std::string::npos ? text.size() : next;
        const std::string block = text.substr(v, block_end - v);
        const size_t eid_mark = block.find("\"EID\"");
        if (eid_mark == std::string::npos) {
            pos = block_end;
            continue;
        }
        const size_t addr_key = block.find("\"addr\"", eid_mark);
        if (addr_key == std::string::npos) {
            return Status::Error(Code::Einval, "rootinfo EID addr missing");
        }
        const size_t q1 = block.find('"', addr_key + 6);
        const size_t q2 = q1 == std::string::npos ? std::string::npos : block.find('"', q1 + 1);
        if (q1 == std::string::npos || q2 == std::string::npos) {
            return Status::Error(Code::Einval, "rootinfo EID addr malformed");
        }
        std::vector<uint8_t> eid(kEidLen, 0);
        Status s = ParseEidHex(block.substr(q1 + 1, q2 - q1 - 1), &eid);
        if (s.IsError()) {
            return s;
        }
        eids.push_back(std::move(eid));
        pos = block_end;
    }
    if (eids.size() < world) {
        return Status::Error(Code::Einval, "rootinfo rank entries fewer than world");
    }
    *out = std::move(eids);
    return Status::Ok();
}

std::string ReadWholeFile(const std::string& path, bool* ok)
{
    FILE* fp = std::fopen(path.c_str(), "rb");
    if (fp == nullptr) {
        *ok = false;
        return std::string();
    }
    std::string text;
    char buf[4096];
    size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof(buf), fp)) > 0) {
        text.append(buf, n);
    }
    std::fclose(fp);
    *ok = true;
    return text;
}

}  // namespace

Status LoadEidConf(const std::string& path, uint32_t world,
                   std::vector<std::vector<uint8_t>>* out)
{
    bool ok = false;
    const std::string text = ReadWholeFile(path, &ok);
    if (!ok) {
        return Status::Error(Code::Enoent, "eid conf open failed: " + path);
    }
    const size_t head = SkipBlank(text, 0);
    if (head < text.size() && text[head] == '{') {
        return ParseRootInfoJson(text, world, out);
    }
    return ParseFlatText(text, world, out);
}

}  // namespace jsfs::pool
