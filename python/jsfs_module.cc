#include <pybind11/pybind11.h>

#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>

#include "cabi_internal.h"
#include "jsfs.h"
#include "pool_backend.h"
#include "session.h"

namespace py = pybind11;

namespace {

std::string ErrText(int32_t code)
{
    return "jsfs error code " + std::to_string(static_cast<int>(code));
}

jsfs::client::Session* CurrentSession()
{
    jsfs::client::Session* session = jsfs::client::CabiSession();
    if (session == nullptr) {
        throw std::runtime_error("jsfs not initialized");
    }
    return session;
}

jsfs::pool::LocalView ArenaView(jsfs::client::Session* session, uint64_t dva)
{
    jsfs::pool::LocalView view;
    const jsfs::Status s = session->backend()->GvaToLocalPtr(jsfs::Gva::From(dva), &view);
    if (s.IsError()) {
        throw std::runtime_error("arena map failed: " + s.message());
    }
    return view;
}

class PyLock {
public:
    explicit PyLock(jsfs_lock_t* handle) : handle_(handle) {}

    PyLock(PyLock&& other) noexcept : handle_(other.handle_) { other.handle_ = nullptr; }

    PyLock& operator=(PyLock&& other) noexcept
    {
        if (this != &other) {
            if (handle_ != nullptr) {
                jsfs_unlock(handle_);
            }
            handle_ = other.handle_;
            other.handle_ = nullptr;
        }
        return *this;
    }

    PyLock(const PyLock&) = delete;
    PyLock& operator=(const PyLock&) = delete;

    ~PyLock()
    {
        if (handle_ != nullptr) {
            jsfs_unlock(handle_);
            handle_ = nullptr;
        }
    }

    void Release()
    {
        if (handle_ == nullptr) {
            throw std::runtime_error("lock already released");
        }
        const int32_t rc = jsfs_unlock(handle_);
        handle_ = nullptr;
        if (rc != JSFS_OK) {
            throw std::runtime_error(ErrText(rc));
        }
    }

private:
    jsfs_lock_t* handle_ = nullptr;
};

class PyFile {
public:
    explicit PyFile(jsfs_file_t* file) : file_(file) {}

    PyFile(PyFile&& other) noexcept : file_(other.file_) { other.file_ = nullptr; }

    PyFile& operator=(PyFile&& other) noexcept
    {
        if (this != &other) {
            if (file_ != nullptr) {
                jsfs_close(file_, 0);
            }
            file_ = other.file_;
            other.file_ = nullptr;
        }
        return *this;
    }

    PyFile(const PyFile&) = delete;
    PyFile& operator=(const PyFile&) = delete;

    ~PyFile()
    {
        if (file_ != nullptr) {
            jsfs_close(file_, 0);
            file_ = nullptr;
        }
    }

    py::bytes Read(uint64_t offset, uint64_t size)
    {
        if (file_ == nullptr) {
            throw std::runtime_error("file already closed");
        }
        if (size == 0) {
            return py::bytes("");
        }
        jsfs::client::Session* session = CurrentSession();
        uint64_t dva = 0;
        jsfs::Status s = session->AllocDeviceBuffer(size, &dva);
        if (s.IsError()) {
            throw std::runtime_error("arena alloc failed: " + s.message());
        }
        jsfs_io_seg_t seg{};
        seg.file_offset = offset;
        seg.local_dva = dva;
        seg.size = size;
        jsfs_io_batch_t batch{};
        batch.segs = &seg;
        batch.count = 1;
        int32_t rc = 0;
        {
            py::gil_scoped_release release;
            rc = jsfs_submit(file_, &batch, nullptr);
        }
        if (rc != JSFS_OK) {
            throw std::runtime_error("submit failed: " + ErrText(rc));
        }
        const jsfs::pool::LocalView view = ArenaView(session, dva);
        return py::bytes(static_cast<const char*>(view.ptr), size);
    }

    void Write(uint64_t offset, const std::string& data)
    {
        if (file_ == nullptr) {
            throw std::runtime_error("file already closed");
        }
        if (data.empty()) {
            return;
        }
        jsfs::client::Session* session = CurrentSession();
        uint64_t dva = 0;
        jsfs::Status s = session->AllocDeviceBuffer(data.size(), &dva);
        if (s.IsError()) {
            throw std::runtime_error("arena alloc failed: " + s.message());
        }
        const jsfs::pool::LocalView view = ArenaView(session, dva);
        std::memcpy(view.ptr, data.data(), data.size());

        int32_t rc = 0;
        {
            py::gil_scoped_release release;
            rc = jsfs_prepare_write(file_, offset, data.size());
            if (rc == JSFS_OK) {
                jsfs_io_seg_t seg{};
                seg.file_offset = offset;
                seg.local_dva = dva;
                seg.size = data.size();
                seg.is_write = 1;
                jsfs_io_batch_t batch{};
                batch.segs = &seg;
                batch.count = 1;
                rc = jsfs_submit(file_, &batch, nullptr);
            }
            if (rc == JSFS_OK) {
                rc = jsfs_commit(file_, 0);
            }
        }
        if (rc != JSFS_OK) {
            throw std::runtime_error("write failed: " + ErrText(rc));
        }
    }

    void Refresh(uint64_t expected)
    {
        if (file_ == nullptr) {
            throw std::runtime_error("file already closed");
        }
        const int32_t rc = jsfs_refresh(file_, expected);
        if (rc != JSFS_OK) {
            throw std::runtime_error("refresh failed: " + ErrText(rc));
        }
    }

    PyLock Lock(const std::string& mode, uint32_t ttl_ms)
    {
        if (file_ == nullptr) {
            throw std::runtime_error("file already closed");
        }
        uint32_t flag = 0;
        if (mode == "ex") {
            flag = JSFS_LOCK_EX;
        } else if (mode == "shared") {
            flag = JSFS_LOCK_SHARED;
        } else {
            throw std::invalid_argument("mode must be 'ex' or 'shared'");
        }
        jsfs_lock_t* handle = nullptr;
        const int32_t rc = jsfs_lock(file_, flag, ttl_ms, &handle);
        if (rc != JSFS_OK) {
            throw std::runtime_error("lock failed: " + ErrText(rc));
        }
        PyLock lock(handle);
        return lock;
    }

    void Close()
    {
        if (file_ == nullptr) {
            return;
        }
        const int32_t rc = jsfs_close(file_, 0);
        file_ = nullptr;
        if (rc != JSFS_OK) {
            throw std::runtime_error("close failed: " + ErrText(rc));
        }
    }

private:
    jsfs_file_t* file_ = nullptr;
};

void Init(uint64_t fsid, const std::string& store_url, const py::object& rank,
          const py::object& data_dir)
{
    if (!rank.is_none()) {
        const long value = rank.cast<long>();
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%ld", value);
        ::setenv("JSFS_RANK", buf, 1);
    }
    if (!data_dir.is_none()) {
        ::setenv("JSFS_DATA_DIR", data_dir.cast<std::string>().c_str(), 1);
    }
    jsfs_config_t cfg;
    std::memset(&cfg, 0, sizeof(cfg));
    cfg.struct_size = sizeof(jsfs_config_t);
    cfg.abi_version = JSFS_ABI_VERSION;
    cfg.fsid = fsid;
    if (store_url.size() >= sizeof(cfg.store_url)) {
        throw std::invalid_argument("store_url too long");
    }
    std::memcpy(cfg.store_url, store_url.data(), store_url.size());
    const int32_t rc = jsfs_init(&cfg);
    if (rc != JSFS_OK) {
        throw std::runtime_error("init failed: " + ErrText(rc));
    }
}

void Uninit()
{
    jsfs_uninit();
}

PyFile Open(const std::string& path, const std::string& mode)
{
    uint32_t flags = 0;
    if (mode == "r") {
        flags = JSFS_OPEN_READ;
    } else if (mode == "rw") {
        flags = JSFS_OPEN_READ | JSFS_OPEN_WRITE;
    } else {
        throw std::invalid_argument("mode must be 'r' or 'rw'");
    }
    jsfs_file_t* file = nullptr;
    const int32_t rc = jsfs_open(path.c_str(), flags, nullptr, &file);
    if (rc != JSFS_OK) {
        throw std::runtime_error("open failed: " + ErrText(rc) + " path=" + path);
    }
    return PyFile(file);
}

}  // namespace

PYBIND11_MODULE(jsfs, m)
{
    m.doc() = "JSFS SDK python binding";

    m.def("init", &Init, py::arg("fsid"), py::arg("store_url") = std::string(),
          py::arg("rank") = py::none(), py::arg("data_dir") = py::none());
    m.def("uninit", &Uninit);
    m.def("open", &Open, py::arg("path"), py::arg("mode") = "r");

    py::class_<PyFile>(m, "File")
        .def("read", &PyFile::Read, py::arg("offset"), py::arg("size"))
        .def("write", &PyFile::Write, py::arg("offset"), py::arg("data"))
        .def("refresh", &PyFile::Refresh, py::arg("expected") = 0)
        .def("lock", &PyFile::Lock, py::arg("mode"), py::arg("ttl_ms") = 10000)
        .def("close", &PyFile::Close);

    py::class_<PyLock>(m, "Lock").def("release", &PyLock::Release);
}
