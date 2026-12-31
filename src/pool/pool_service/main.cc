#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

#include "far_device.h"
#include "pool_server.h"

namespace {

bool ParseUint16(const char* text, uint16_t* out)
{
    char* end = nullptr;
    const unsigned long value = std::strtoul(text, &end, 0);
    if (end == nullptr || *end != '\0' || value > 0xFFFF) {
        return false;
    }
    *out = static_cast<uint16_t>(value);
    return true;
}

}  // namespace

int main(int argc, char** argv)
{
    const char* host = "127.0.0.1";
    uint16_t port = 7789;
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::strcmp(argv[i], "--host") == 0) {
            host = argv[i + 1];
        } else if (std::strcmp(argv[i], "--port") == 0) {
            if (!ParseUint16(argv[i + 1], &port)) {
                std::fprintf(stderr, "jsfs_poold: invalid port: %s\n", argv[i + 1]);
                return 2;
            }
        }
    }

    jsfs::pool::PoolServer server;
    jsfs::pool::IFarDevice* far_device = jsfs::pool::CreateFarDevice();
    if (far_device != nullptr) {
        server.SetFarDevice(far_device);
    }
    const jsfs::Status s = server.Start(host, port);
    if (s.IsError()) {
        std::fprintf(stderr, "jsfs_poold: start failed: %s\n", s.message().c_str());
        return 1;
    }
    std::fprintf(stderr, "jsfs_poold: listening %s:%u\n", host,
                 static_cast<unsigned>(server.port()));
    while (true) {
        std::this_thread::sleep_for(std::chrono::hours(24));
    }
    return 0;
}
