#pragma once

#include <memory>
#include <vector>

#include "pool_backend.h"
#include "poold_client.h"
#include "pool_server.h"

namespace jsfs_test {

class PoolHost {
public:
    ~PoolHost()
    {
        for (auto it = clients_.rbegin(); it != clients_.rend(); ++it) {
            (*it)->Leave();
            (*it)->Close();
        }
        server_.Stop();
    }

    bool Start(uint64_t fsid, uint32_t world, uint64_t dram, uint64_t hbm)
    {
        if (!server_.Start("127.0.0.1", 0).IsOk()) {
            return false;
        }
        first_ = JoinRank(fsid, world, dram, hbm, 0);
        return first_ != nullptr;
    }

    jsfs::pool::PooldClient* JoinRank(uint64_t fsid, uint32_t world, uint64_t dram,
                                      uint64_t hbm, uint32_t rank)
    {
        auto client = std::make_unique<jsfs::pool::PooldClient>();
        if (client->Connect("127.0.0.1", server_.port()).IsError()) {
            return nullptr;
        }
        jsfs::Status s = client->Create(fsid, world, dram, hbm);
        if (s.IsError() && s.code() != jsfs::Code::Ebusy && s.code() != jsfs::Code::Eexists) {
            client->Close();
            return nullptr;
        }
        if (client->Join(fsid, rank, 60000).IsError()) {
            client->Close();
            return nullptr;
        }
        clients_.emplace_back(std::move(client));
        return clients_.back().get();
    }

    jsfs::pool::PoolConfig Config(uint64_t fsid, jsfs::pool::PooldClient* client,
                                  const std::string& data_dir = "/dev/shm")
    {
        jsfs::pool::PoolConfig config;
        config.fsid = fsid;
        config.world_size = client->world();
        config.rank_id = client->rank();
        config.max_dram_size = client->max_dram();
        config.max_hbm_size = client->max_hbm();
        config.data_dir = data_dir;
        config.poold = client;
        return config;
    }

    jsfs::pool::PooldClient* first()
    {
        return first_;
    }

private:
    jsfs::pool::PoolServer server_;
    std::vector<std::unique_ptr<jsfs::pool::PooldClient>> clients_;
    jsfs::pool::PooldClient* first_ = nullptr;
};

}  // namespace jsfs_test
