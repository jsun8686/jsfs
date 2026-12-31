#include "eid_conf.h"

#include <sys/stat.h>

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>

namespace jsfs::pool {

namespace {

std::string Trim(const std::string& value)
{
    size_t begin = 0;
    size_t end = value.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(value[begin])) != 0) {
        begin += 1;
    }
    while (end > begin && std::isspace(static_cast<unsigned char>(value[end - 1])) != 0) {
        end -= 1;
    }
    return value.substr(begin, end - begin);
}

bool ReadWholeFile(const std::string& path, std::string* out)
{
    std::ifstream file(path, std::ios::binary);
    if (!file.is_open()) {
        return false;
    }
    std::string content((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    *out = std::move(content);
    return true;
}

bool ParseEidHex(const std::string& text, std::vector<uint8_t>* out)
{
    if (text.size() != kEidLen * 2) {
        return false;
    }
    out->resize(kEidLen);
    for (size_t i = 0; i < kEidLen; ++i) {
        const auto hex = [c = text[2 * i]]() -> int {
            if (c >= '0' && c <= '9') {
                return c - '0';
            }
            if (c >= 'a' && c <= 'f') {
                return c - 'a' + 10;
            }
            if (c >= 'A' && c <= 'F') {
                return c - 'A' + 10;
            }
            return -1;
        }();
        const auto low = [c = text[2 * i + 1]]() -> int {
            if (c >= '0' && c <= '9') {
                return c - '0';
            }
            if (c >= 'a' && c <= 'f') {
                return c - 'a' + 10;
            }
            if (c >= 'A' && c <= 'F') {
                return c - 'A' + 10;
            }
            return -1;
        }();
        if (hex < 0 || low < 0) {
            return false;
        }
        (*out)[i] = static_cast<uint8_t>((hex << 4) | low);
    }
    return true;
}

bool FindDeviceEntry(const std::string& text, uint32_t device_id, std::string* eid_hex)
{
    const std::string dev_key = "\"device_id\"";
    size_t pos = 0;
    while (true) {
        const size_t entry = text.find(dev_key, pos);
        if (entry == std::string::npos) {
            return false;
        }
        const size_t colon = text.find(':', entry + dev_key.size());
        if (colon == std::string::npos) {
            return false;
        }
        size_t v = colon + 1;
        while (v < text.size() && std::isspace(static_cast<unsigned char>(text[v])) != 0) {
            v += 1;
        }
        uint64_t value = 0;
        bool valid = false;
        while (v < text.size() && std::isdigit(static_cast<unsigned char>(text[v])) != 0) {
            value = value * 10 + static_cast<uint64_t>(text[v] - '0');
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
            pos = block_end;
            continue;
        }
        const size_t q1 = block.find('"', addr_key + 6);
        const size_t q2 = q1 == std::string::npos ? std::string::npos : block.find('"', q1 + 1);
        if (q1 == std::string::npos || q2 == std::string::npos) {
            pos = block_end;
            continue;
        }
        if (value == static_cast<uint64_t>(device_id)) {
            *eid_hex = Trim(block.substr(q1 + 1, q2 - q1 - 1));
            return true;
        }
        pos = block_end;
    }
}

}  // namespace

std::string DefaultRootInfoPath()
{
    const char* env = std::getenv("JSFS_EID_CONF");
    if (env != nullptr && env[0] != '\0') {
        return env;
    }
    return "/etc/hccl_rootinfo.json";
}

Status FindEidByDevice(const std::string& rootinfo_path, uint32_t device_id,
                       std::vector<uint8_t>* out)
{
    if (out == nullptr) {
        return Status::Error(Code::Einval, "invalid args");
    }
    std::string text;
    if (!ReadWholeFile(rootinfo_path, &text)) {
        return Status::Error(Code::Enoent, "rootinfo open failed: " + rootinfo_path);
    }
    std::string eid_hex;
    if (!FindDeviceEntry(text, device_id, &eid_hex)) {
        return Status::Error(Code::Enoent, "device_id not found in rootinfo");
    }
    if (!ParseEidHex(eid_hex, out)) {
        return Status::Error(Code::Einval, "rootinfo EID addr malformed");
    }
    return Status::Ok();
}

}  // namespace jsfs::pool
