#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

#include "store_service.h"

int main(int argc, char** argv)
{
    const char* host = "127.0.0.1";
    uint16_t port = 7788;
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::strcmp(argv[i], "--host") == 0) {
            host = argv[i + 1];
        } else if (std::strcmp(argv[i], "--port") == 0) {
            port = static_cast<uint16_t>(std::strtoul(argv[i + 1], nullptr, 0));
        }
    }

    jsfs::control::StoreService service;
    const jsfs::Status s = service.Start(host, port);
    if (s.IsError()) {
        std::fprintf(stderr, "jsfs_store: start failed: %s\n", s.message().c_str());
        return 1;
    }
    std::fprintf(stderr, "jsfs_store: listening %s:%u\n", host,
                 static_cast<unsigned>(service.port()));
    while (true) {
        std::this_thread::sleep_for(std::chrono::hours(24));
    }
    return 0;
}
