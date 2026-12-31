#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "status.h"

namespace jsfs::control {

constexpr uint32_t kFrameMagic = 0x4A434652u;
constexpr uint16_t kFrameHeaderSize = 16;
constexpr uint16_t kFlagResponse = 0x8000u;

constexpr uint16_t kOpPing = 0x0001;
constexpr uint16_t kOpGet = 0x0002;
constexpr uint16_t kOpSet = 0x0003;
constexpr uint16_t kOpCas = 0x0004;
constexpr uint16_t kOpLease = 0x0005;
constexpr uint16_t kOpRenew = 0x0006;
constexpr uint16_t kOpRelease = 0x0007;
constexpr uint16_t kOpWatch = 0x0008;
constexpr uint16_t kOpUnwatch = 0x0009;
constexpr uint16_t kOpEvent = 0x000A;
constexpr uint16_t kOpScan = 0x000B;
constexpr uint16_t kOpPoolCreate = 0x0201;
constexpr uint16_t kOpPoolJoin = 0x0202;
constexpr uint16_t kOpPoolRenew = 0x0203;
constexpr uint16_t kOpPoolLeave = 0x0204;
constexpr uint16_t kOpPoolAlloc = 0x0205;
constexpr uint16_t kOpPoolInfo = 0x0206;
constexpr uint16_t kOpPoolRead = 0x0207;
constexpr uint16_t kOpPoolWrite = 0x0208;
constexpr uint16_t kOpPoolLink = 0x0209;

constexpr uint32_t kProtoOk = 0;
constexpr uint32_t kProtoMismatch = 1;
constexpr uint32_t kProtoNoent = 2;
constexpr uint32_t kProtoError = 3;
constexpr uint32_t kProtoHeld = 4;

struct Frame {
    uint16_t opcode = 0;
    uint16_t flags = 0;
    uint32_t request_id = 0;
    std::vector<uint8_t> payload;
};

struct Writer {
    std::vector<uint8_t> buf;

    void U32(uint32_t value)
    {
        for (int i = 0; i < 4; ++i) {
            buf.push_back(static_cast<uint8_t>((value >> (8 * i)) & 0xFF));
        }
    }

    void U64(uint64_t value)
    {
        for (int i = 0; i < 8; ++i) {
            buf.push_back(static_cast<uint8_t>((value >> (8 * i)) & 0xFF));
        }
    }

    void Prepend(uint32_t value)
    {
        const uint8_t bytes[4] = {static_cast<uint8_t>(value & 0xFF),
                                  static_cast<uint8_t>((value >> 8) & 0xFF),
                                  static_cast<uint8_t>((value >> 16) & 0xFF),
                                  static_cast<uint8_t>((value >> 24) & 0xFF)};
        buf.insert(buf.begin(), bytes, bytes + 4);
    }

    void Str(const std::string& value)
    {
        U32(static_cast<uint32_t>(value.size()));
        buf.insert(buf.end(), value.begin(), value.end());
    }

    void Buf(const uint8_t* data, size_t count)
    {
        buf.insert(buf.end(), data, data + count);
    }
};

struct Reader {
    const uint8_t* data = nullptr;
    size_t size = 0;
    size_t pos = 0;

    Status U32(uint32_t* out)
    {
        if (pos + 4 > size) {
            return Status::Error(jsfs::Code::Eio, "frame payload truncated");
        }
        uint32_t value = 0;
        for (int i = 0; i < 4; ++i) {
            value |= static_cast<uint32_t>(data[pos + i]) << (8 * i);
        }
        pos += 4;
        *out = value;
        return Status::Ok();
    }

    Status U64(uint64_t* out)
    {
        if (pos + 8 > size) {
            return Status::Error(jsfs::Code::Eio, "frame payload truncated");
        }
        uint64_t value = 0;
        for (int i = 0; i < 8; ++i) {
            value |= static_cast<uint64_t>(data[pos + i]) << (8 * i);
        }
        pos += 8;
        *out = value;
        return Status::Ok();
    }

    Status Str(std::string* out)
    {
        uint32_t len = 0;
        Status s = U32(&len);
        if (s.IsError()) {
            return s;
        }
        if (pos + len > size) {
            return Status::Error(jsfs::Code::Eio, "frame payload truncated");
        }
        out->assign(reinterpret_cast<const char*>(data + pos), len);
        pos += len;
        return Status::Ok();
    }

    Status Skip(size_t bytes)
    {
        if (pos + bytes > size) {
            return Status::Error(jsfs::Code::Eio, "frame payload truncated");
        }
        pos += bytes;
        return Status::Ok();
    }
};

std::vector<uint8_t> EncodeFrame(const Frame& frame);
Status DecodeFrameHeader(const uint8_t* raw, size_t size, uint32_t* total_len, uint16_t* opcode,
                         uint16_t* flags, uint32_t* request_id);
Status ReadFrame(int fd, uint64_t timeout_ms, Frame* out);
Status WriteFrame(int fd, const Frame& frame, uint64_t timeout_ms);

uint32_t ProtoToCode(uint32_t proto_status);

}  // namespace jsfs::control
