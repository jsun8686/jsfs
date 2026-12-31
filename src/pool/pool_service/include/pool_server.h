#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "far_device.h"
#include "status.h"

namespace jsfs::pool {

class PoolServer {
public:
    PoolServer();
    ~PoolServer();

    PoolServer(const PoolServer&) = delete;
    PoolServer& operator=(const PoolServer&) = delete;

    Status Start(const std::string& host, uint16_t port);
    void Stop();

    uint16_t port() const;

    void SetFarDevice(IFarDevice* device);

private:
    void ServeConnection(int fd);

    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace jsfs::pool
