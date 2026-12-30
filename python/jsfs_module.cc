#include <pybind11/pybind11.h>

#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

#include "jsfs.h"

namespace py = pybind11;

namespace {

std::string ErrText(int32_t code)
{
    return "jsfs error code " + std::to_string(static_cast<int>(code));
}

void Check(int32_t rc, const char* what)
{
    if (rc != JSFS_OK) {
        throw std::runtime_error(std::string(what) + " failed: " + ErrText(rc));
    }
}

struct SegField {
    uint64_t file_offset = 0;
    uint64_t buf_offset = 0;
    uint64_t size = 0;
    uint32_t is_write = 0;
};

class File {
public:
    explicit File(jsfs_file_t* file) : file_(file) {}
    ~File()
    {
        if (file_ != nullptr) {
            jsfs_close(file_, 0);
            file_ = nullptr;
        }
    }
    File(const File&) = delete;
    File& operator=(const File&) = delete;

    jsfs_file_t* handle() const
    {
        return file_;
    }

    void Close()
    {
        if (file_ == nullptr) {
            return;
        }
        jsfs_file_t* file = file_;
        file_ = nullptr;
        Check(jsfs_close(file, 0), "close");
    }

private:
    jsfs_file_t* file_ = nullptr;
};

py::buffer_info RequireBuffer(const py::handle& obj)
{
    if (py::isinstance<py::buffer>(obj)) {
        return obj.cast<py::buffer>().request();
    }
    throw std::invalid_argument("segment local end must be a buffer object");
}

void Init(uint64_t fsid, const std::string& store_url)
{
    jsfs_config_t cfg;
    std::memset(&cfg, 0, sizeof(cfg));
    cfg.struct_size = sizeof(cfg);
    cfg.abi_version = JSFS_ABI_VERSION;
    cfg.fsid = fsid;
    if (store_url.size() >= sizeof(cfg.store_url)) {
        throw std::invalid_argument("store_url too long");
    }
    std::memcpy(cfg.store_url, store_url.data(), store_url.size());
    Check(jsfs_init(&cfg), "init");
}

void Uninit()
{
    jsfs_uninit();
}

File* Open(const std::string& path, uint32_t flags)
{
    jsfs_file_t* file = nullptr;
    Check(jsfs_open(path.c_str(), flags, nullptr, &file), "open");
    return new File(file);
}

void Close(File* file)
{
    if (file == nullptr) {
        throw std::invalid_argument("file is null");
    }
    file->Close();
}

void Submit(File* file, const py::list& segs, uint32_t addr_type)
{
    if (file == nullptr) {
        throw std::invalid_argument("file is null");
    }
    if (addr_type != JSFS_ADDR_GVA && addr_type != JSFS_ADDR_HOST && addr_type != JSFS_ADDR_DEVICE) {
        throw std::invalid_argument("invalid addr_type");
    }
    std::vector<jsfs_io_seg_t> out;
    out.reserve(segs.size());
    for (py::handle item : segs) {
        const py::tuple t = item.cast<py::tuple>();
        if (t.size() != 5) {
            throw std::invalid_argument("segment tuple must be (file_offset, buffer, "
                                        "buffer_offset, size, is_write)");
        }
        jsfs_io_seg_t seg{};
        seg.file_offset = t[0].cast<uint64_t>();
        const py::buffer_info info = RequireBuffer(t[1]);
        seg.local_addr = reinterpret_cast<uint64_t>(info.ptr) + t[2].cast<uint64_t>();
        seg.size = t[3].cast<uint64_t>();
        seg.is_write = t[4].cast<uint32_t>();
        out.push_back(seg);
    }
    jsfs_io_batch_t batch{};
    batch.segs = out.data();
    batch.count = static_cast<uint32_t>(out.size());
    batch.addr_type = addr_type;
    {
        py::gil_scoped_release release;
        Check(jsfs_submit(file->handle(), &batch, nullptr), "submit");
    }
}

void PrepareWrite(File* file, uint64_t offset, uint64_t length)
{
    if (file == nullptr) {
        throw std::invalid_argument("file is null");
    }
    py::gil_scoped_release release;
    Check(jsfs_prepare_write(file->handle(), offset, length), "prepare_write");
}

void Commit(File* file)
{
    if (file == nullptr) {
        throw std::invalid_argument("file is null");
    }
    py::gil_scoped_release release;
    Check(jsfs_commit(file->handle(), 0), "commit");
}

void Refresh(File* file, uint64_t expected_layout)
{
    if (file == nullptr) {
        throw std::invalid_argument("file is null");
    }
    py::gil_scoped_release release;
    Check(jsfs_refresh(file->handle(), expected_layout), "refresh");
}

void RegisterBuffer(const py::buffer& buf, uint32_t addr_type)
{
    const py::buffer_info info = buf.request();
    const uint64_t size = static_cast<uint64_t>(info.size) * static_cast<uint64_t>(info.itemsize);
    Check(jsfs_register_buffer(info.ptr, size, addr_type), "register_buffer");
}

void UnregisterBuffer(const py::buffer& buf)
{
    const py::buffer_info info = buf.request();
    Check(jsfs_unregister_buffer(info.ptr), "unregister_buffer");
}

}  // namespace

PYBIND11_MODULE(jsfs, m)
{
    m.doc() = "JSFS SDK python binding";

    m.attr("ADDR_GVA") = JSFS_ADDR_GVA;
    m.attr("ADDR_HOST") = JSFS_ADDR_HOST;
    m.attr("ADDR_DEVICE") = JSFS_ADDR_DEVICE;
    m.attr("OPEN_READ") = JSFS_OPEN_READ;
    m.attr("OPEN_WRITE") = JSFS_OPEN_WRITE;
    m.attr("OPEN_STRICT") = JSFS_OPEN_STRICT;

    m.def("init", &Init, py::arg("fsid"), py::arg("store_url"));
    m.def("uninit", &Uninit);
    m.def("open", &Open, py::arg("path"), py::arg("flags"));
    m.def("submit", &Submit, py::arg("file"), py::arg("segs"), py::arg("addr_type"));
    m.def("prepare_write", &PrepareWrite, py::arg("file"), py::arg("offset"), py::arg("length"));
    m.def("commit", &Commit, py::arg("file"));
    m.def("refresh", &Refresh, py::arg("file"), py::arg("expected_layout") = 0);
    m.def("close", &Close, py::arg("file"));
    m.def("register_buffer", &RegisterBuffer, py::arg("buffer"), py::arg("addr_type"));
    m.def("unregister_buffer", &UnregisterBuffer, py::arg("buffer"));

    py::class_<File>(m, "File").def("close", &File::Close);
}
