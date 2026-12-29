#include "session.h"

#include <fcntl.h>
#include <unistd.h>

#include <cstdlib>
#include <cstdio>
#include <cstring>

#include "pool_registry.h"

namespace jsfs::client {

namespace {

constexpr uint64_t kArenaBytes = 64ull * 1024 * 1024;
constexpr uint32_t kPoolLeaseTtlMs = 30000;

bool ParseRecord(const std::string& record, std::string* data_dir, uint64_t* super_a,
                 std::string* backend, std::string* poold_host, uint16_t* poold_port)
{
    size_t pos = 0;
    std::vector<std::string> fields;
    while (true) {
        const size_t sep = record.find('|', pos);
        if (sep == std::string::npos) {
            fields.push_back(record.substr(pos));
            break;
        }
        fields.push_back(record.substr(pos, sep - pos));
        pos = sep + 1;
    }
    if (fields.size() < 4 || fields[0].empty() || fields[3].empty()) {
        return false;
    }
    *data_dir = fields[0];
    *super_a = std::strtoull(fields[1].c_str(), nullptr, 16);
    *backend = fields[2];
    const std::string& poold = fields[3];
    const size_t colon = poold.find(':');
    if (colon == std::string::npos || colon == 0) {
        return false;
    }
    *poold_host = poold.substr(0, colon);
    *poold_port = static_cast<uint16_t>(
        std::strtoul(poold.substr(colon + 1).c_str(), nullptr, 10));
    return *poold_port != 0 && *super_a != 0;
}

}  // namespace

Session::Session() = default;

Session::~Session()
{
    if (backend_ != nullptr) {
        backend_->Shutdown();
    }
    if (poold_ != nullptr) {
        poold_->Leave();
        poold_->Close();
    }
    if (control_store_ != nullptr) {
        control_store_->Close();
    }
}

Status Session::Create(const SessionConfig& config, std::unique_ptr<Session>* out)
{
    if (out == nullptr) {
        return Status::Error(Code::Einval, "invalid args");
    }
    if (config.fsid == 0) {
        return Status::Error(Code::Einval, "fsid required");
    }
    auto session = std::make_unique<Session>();
    Status s = session->Init(config);
    if (s.IsError()) {
        return s;
    }
    *out = std::move(session);
    return Status::Ok();
}

Status Session::Init(const SessionConfig& config)
{
    config_ = config;
    if (config_.store_host.empty() || config_.store_port == 0) {
        return Status::Error(Code::Einval, "store_url required");
    }

    Status s = BindControlStore();
    if (s.IsError()) {
        return s;
    }

    poold_ = std::make_unique<pool::PooldClient>();
    s = poold_->Connect(poold_host_, poold_port_);
    if (s.IsError()) {
        return s;
    }
    s = poold_->Join(config_.fsid, 0xFFFFFFFFu, kPoolLeaseTtlMs);
    if (s.IsError()) {
        return s;
    }

    backend_ = pool::CreatePoolBackend(backend_name_);
    if (backend_ == nullptr) {
        return Status::Error(Code::Enodev, "pool backend unavailable: " + backend_name_);
    }
    pool::PoolConfig pool_config;
    pool_config.fsid = config_.fsid;
    pool_config.world_size = poold_->world();
    pool_config.rank_id = poold_->rank();
    pool_config.max_dram_size = poold_->max_dram();
    pool_config.max_hbm_size = poold_->max_hbm();
    pool_config.data_dir = data_dir_;
    pool_config.poold = poold_.get();
    s = backend_->Join(pool_config);
    if (s.IsError()) {
        return s;
    }

    allocator_ = std::make_unique<meta::MetaAllocator>(backend_.get());
    s = allocator_->Init();
    if (s.IsError()) {
        return s;
    }
    store_ = std::make_unique<meta::MetaStore>(backend_.get(), config_.fsid);
    s = store_->Init(allocator_.get(), 2);
    if (s.IsError()) {
        return s;
    }
    dir_tree_ = std::make_unique<meta::DirTree>(store_.get(), allocator_.get());
    extent_tree_ = std::make_unique<meta::ExtentTree>(store_.get(), allocator_.get());

    s = LoadRoot();
    if (s.IsError()) {
        return s;
    }
    return Status::Ok();
}

Status Session::BindControlStore()
{
    control_store_ = std::make_unique<control::StoreClient>();
    Status s = control_store_->Connect(config_.store_host, config_.store_port);
    if (s.IsError()) {
        control_store_.reset();
        return s;
    }
    char key[48];
    std::snprintf(key, sizeof(key), "pool:%016llx",
                  static_cast<unsigned long long>(config_.fsid));
    std::string record;
    if (control_store_->Get(key, &record).IsError()) {
        control_store_->Close();
        control_store_.reset();
        return Status::Error(Code::Enoent, "pool record missing in control store");
    }
    if (!ParseRecord(record, &data_dir_, &super_record_a_, &backend_name_, &poold_host_,
                     &poold_port_)) {
        control_store_->Close();
        control_store_.reset();
        return Status::Error(Code::Einval, "pool record malformed");
    }
    return Status::Ok();
}

Status Session::LoadRoot()
{
    const meta::SuperblockLocation loc{Gva::From(super_record_a_),
                                       Gva::From(super_record_a_ + meta::kSuperRecordDelta)};
    meta::SuperblockData data;
    Status s = meta::SuperblockLoad(*store_, loc, &data);
    if (s.IsError()) {
        return s;
    }
    root_gva_ = data.root_inode_gva;
    return Status::Ok();
}

pool::IPoolBackend* Session::backend() const
{
    return backend_.get();
}

meta::MetaAllocator* Session::allocator() const
{
    return allocator_.get();
}

meta::MetaStore* Session::store() const
{
    return store_.get();
}

meta::DirTree* Session::dir_tree() const
{
    return dir_tree_.get();
}

meta::ExtentTree* Session::extent_tree() const
{
    return extent_tree_.get();
}

uint64_t Session::fsid() const
{
    return config_.fsid;
}

Gva Session::root_gva() const
{
    return root_gva_;
}

const std::string& Session::data_dir() const
{
    return data_dir_;
}

StreamMgr* Session::streams()
{
    return &streams_;
}

control::StoreClient* Session::control_store() const
{
    return control_store_.get();
}

pool::PooldClient* Session::poold() const
{
    return poold_.get();
}

std::string Session::InvalKey(uint64_t ino_value) const
{
    char key[64];
    std::snprintf(key, sizeof(key), "inval:%016llx:%llu",
                  static_cast<unsigned long long>(config_.fsid),
                  static_cast<unsigned long long>(ino_value));
    return key;
}

Status Session::EnsureArena()
{
    if (arena_size_ != 0) {
        return Status::Ok();
    }
    if (arena_failed_) {
        return Status::Error(Code::Enospc, "device arena exhausted");
    }
    pool::GvaInfo info;
    Status s = backend_->Allocate(kArenaBytes, pool::Media::DEVICE, &info);
    if (s.IsError()) {
        arena_failed_ = true;
        return Status::Error(Code::Enodev, "device arena unavailable: " + s.message());
    }
    arena_base_ = info.gva;
    arena_size_ = info.size;
    arena_used_ = 0;
    return Status::Ok();
}

Status Session::AllocDeviceBuffer(uint64_t size, uint64_t* dva)
{
    if (dva == nullptr || size == 0) {
        return Status::Error(Code::Einval, "invalid args");
    }
    Status s = EnsureArena();
    if (s.IsError()) {
        return s;
    }
    if (arena_used_ + size > arena_size_) {
        return Status::Error(Code::Enospc, "device arena exhausted");
    }
    *dva = arena_base_.Value() + arena_used_;
    arena_used_ += size;
    return Status::Ok();
}

bool Session::DeviceBufferValid(uint64_t dva, uint64_t size) const
{
    if (arena_size_ == 0) {
        return false;
    }
    return dva >= arena_base_.Value() && dva + size <= arena_base_.Value() + arena_used_;
}

Gva Session::arena_base() const
{
    return arena_base_;
}

uint64_t Session::arena_size() const
{
    return arena_size_;
}

uint64_t Session::arena_used() const
{
    return arena_used_;
}

}  // namespace jsfs::client