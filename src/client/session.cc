#include "session.h"

#include <fcntl.h>
#include <unistd.h>

#include <cstdlib>
#include <cstring>

#include "mf_pool_backend.h"
#include "pool_registry.h"

namespace jsfs::client {

namespace {

constexpr uint64_t kArenaBytes = 64ull * 1024 * 1024;

}  // namespace

Session::Session() = default;

Session::~Session()
{
    if (control_store_ != nullptr) {
        control_store_->Close();
    }
    if (backend_ != nullptr) {
        backend_->Shutdown();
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
    Status s = BindControlStore();
    if (s.IsError()) {
        return s;
    }
    backend_ = pool::CreatePoolBackend("mf");
    if (backend_ == nullptr) {
        return Status::Error(Code::Enodev, "pool backend unavailable");
    }

    pool::PoolConfig hint;
    hint.fsid = config_.fsid;
    hint.data_dir = config_.data_dir;
    pool::PoolConfig discovered;
    s = pool::MfPoolBackend::Inspect(hint, &discovered);
    if (s.IsError()) {
        return Status::Error(Code::Enodev, "pool discover failed: " + s.message());
    }
    discovered.rank_id = config_.rank_id;
    discovered.data_dir = config_.data_dir;
    s = backend_->Join(discovered);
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
    if (config_.store_host.empty() || config_.store_port == 0) {
        return Status::Ok();
    }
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
    const size_t sep = record.find('|');
    const std::string data_dir = sep == std::string::npos ? record : record.substr(0, sep);
    if (!data_dir.empty()) {
        config_.data_dir = data_dir;
    }
    return Status::Ok();
}

Status Session::LoadRoot()
{
    char locator[256];
    std::snprintf(locator, sizeof(locator), "%s/jsfs_loc_%016llx", config_.data_dir.c_str(),
                  static_cast<unsigned long long>(config_.fsid));
    FILE* fp = std::fopen(locator, "r");
    if (fp == nullptr) {
        return Status::Error(Code::Enoent, std::string("locator missing: ") + locator);
    }
    char line[64] = {};
    const char* got = std::fgets(line, sizeof(line), fp);
    std::fclose(fp);
    if (got == nullptr) {
        return Status::Error(Code::Eio, "locator empty");
    }
    char* end = nullptr;
    const unsigned long long value = std::strtoull(line, &end, 16);
    if (end == line) {
        return Status::Error(Code::Eio, "locator malformed");
    }

    meta::SuperblockLocation loc;
    loc.record_a = Gva::From(value);
    loc.record_b = Gva::From(value + meta::kSuperRecordDelta);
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
    return config_.data_dir;
}

StreamMgr* Session::streams()
{
    return &streams_;
}

control::StoreClient* Session::control_store() const
{
    return control_store_.get();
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
