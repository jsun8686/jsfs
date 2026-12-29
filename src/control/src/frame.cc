#include "frame.h"

#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>

namespace jsfs::control {

namespace {

Status WaitFd(int fd, uint64_t timeout_ms, bool readable)
{
    struct pollfd pfd = {};
    pfd.fd = fd;
    pfd.events = readable ? POLLIN : POLLOUT;
    const int ready = ::poll(&pfd, 1, static_cast<int>(timeout_ms));
    if (ready == 0) {
        return Status::Error(Code::Etimedout, "frame poll timeout");
    }
    if (ready < 0) {
        return Status::Error(Code::Eio, "frame poll failed");
    }
    return Status::Ok();
}

Status ReadAll(int fd, uint8_t* out, size_t len, uint64_t timeout_ms)
{
    size_t done = 0;
    while (done < len) {
        const uint64_t left = timeout_ms;
        Status s = WaitFd(fd, left, true);
        if (s.IsError()) {
            return s;
        }
        const ssize_t n = ::recv(fd, out + done, len - done, 0);
        if (n == 0) {
            return Status::Error(Code::Eio, "connection closed");
        }
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return Status::Error(Code::Eio, "recv failed");
        }
        done += static_cast<size_t>(n);
    }
    return Status::Ok();
}

Status WriteAll(int fd, const uint8_t* in, size_t len, uint64_t timeout_ms)
{
    size_t done = 0;
    while (done < len) {
        Status s = WaitFd(fd, timeout_ms, false);
        if (s.IsError()) {
            return s;
        }
        const ssize_t n = ::send(fd, in + done, len - done, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return Status::Error(Code::Eio, "send failed");
        }
        done += static_cast<size_t>(n);
    }
    return Status::Ok();
}

}  // namespace

std::vector<uint8_t> EncodeFrame(const Frame& frame)
{
    const uint32_t total = static_cast<uint32_t>(kFrameHeaderSize + frame.payload.size());
    std::vector<uint8_t> raw(total);
    auto put32 = [&raw](size_t off, uint32_t value) {
        for (int i = 0; i < 4; ++i) {
            raw[off + i] = static_cast<uint8_t>((value >> (8 * i)) & 0xFF);
        }
    };
    auto put16 = [&raw](size_t off, uint16_t value) {
        for (int i = 0; i < 2; ++i) {
            raw[off + i] = static_cast<uint8_t>((value >> (8 * i)) & 0xFF);
        }
    };
    put32(0, kFrameMagic);
    put32(4, total);
    put32(8, frame.request_id);
    put16(12, frame.opcode);
    put16(14, frame.flags);
    std::memcpy(raw.data() + kFrameHeaderSize, frame.payload.data(), frame.payload.size());
    return raw;
}

Status DecodeFrameHeader(const uint8_t* raw, size_t size, uint32_t* total_len, uint16_t* opcode,
                         uint16_t* flags, uint32_t* request_id)
{
    if (size < kFrameHeaderSize) {
        return Status::Error(Code::Eio, "frame header short");
    }
    auto get32 = [&raw](size_t off) {
        uint32_t value = 0;
        for (int i = 0; i < 4; ++i) {
            value |= static_cast<uint32_t>(raw[off + i]) << (8 * i);
        }
        return value;
    };
    auto get16 = [&raw](size_t off) {
        uint16_t value = 0;
        for (int i = 0; i < 2; ++i) {
            value |= static_cast<uint16_t>(raw[off + i]) << (8 * i);
        }
        return value;
    };
    if (get32(0) != kFrameMagic) {
        return Status::Error(Code::Eio, "frame magic mismatch");
    }
    *total_len = get32(4);
    *request_id = get32(8);
    *opcode = get16(12);
    *flags = get16(14);
    if (*total_len < kFrameHeaderSize || *total_len > 16u * 1024 * 1024) {
        return Status::Error(Code::Eio, "frame length invalid");
    }
    return Status::Ok();
}

Status ReadFrame(int fd, uint64_t timeout_ms, Frame* out)
{
    uint8_t header[kFrameHeaderSize];
    Status s = ReadAll(fd, header, sizeof(header), timeout_ms);
    if (s.IsError()) {
        return s;
    }
    uint32_t total_len = 0;
    uint32_t request_id = 0;
    uint16_t opcode = 0;
    uint16_t flags = 0;
    s = DecodeFrameHeader(header, sizeof(header), &total_len, &opcode, &flags, &request_id);
    if (s.IsError()) {
        return s;
    }
    out->opcode = opcode;
    out->flags = flags;
    out->request_id = request_id;
    out->payload.resize(total_len - kFrameHeaderSize);
    if (!out->payload.empty()) {
        s = ReadAll(fd, out->payload.data(), out->payload.size(), timeout_ms);
        if (s.IsError()) {
            return s;
        }
    }
    return Status::Ok();
}

Status WriteFrame(int fd, const Frame& frame, uint64_t timeout_ms)
{
    const std::vector<uint8_t> raw = EncodeFrame(frame);
    return WriteAll(fd, raw.data(), raw.size(), timeout_ms);
}

uint32_t ProtoToCode(uint32_t proto_status)
{
    switch (proto_status) {
        case kProtoOk:
            return 0;
        case kProtoMismatch:
            return static_cast<uint32_t>(Code::Estale);
        case kProtoNoent:
            return static_cast<uint32_t>(Code::Enoent);
        case kProtoHeld:
            return static_cast<uint32_t>(Code::Ebusy);
        case kProtoError:
        default:
            return static_cast<uint32_t>(Code::Eio);
    }
}

}  // namespace jsfs::control
