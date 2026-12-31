#include "jsfs_test.h"

#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "eid_conf.h"

namespace {

using jsfs::Code;
using jsfs::Status;
using jsfs::pool::FindEidByDevice;

std::string WriteTemp(const char* name, const std::string& content)
{
    char path[128];
    std::snprintf(path, sizeof(path), "/tmp/jsfs_eid_%s_%d", name, static_cast<int>(::getpid()));
    FILE* fp = std::fopen(path, "w");
    if (fp == nullptr) {
        return std::string();
    }
    std::fwrite(content.data(), 1, content.size(), fp);
    std::fclose(fp);
    return path;
}

const char* kRootInfo =
    "{\"cluster\": {\"device\": ["
    "{\"device_id\": 0, \"addr_type\": [\"EID\"], \"addr\": \"00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff\"},"
    "{\"device_id\": 1, \"addr_type\": [\"EID\"], \"addr\": \"ffeeddccbbaa99887766554433221100ffeeddccbbaa99887766554433221100\"},"
    "{\"device_id\": 7, \"addr_type\": [\"EID\"], \"addr\": \"0102030405060708090a0b0c0d0e0f100102030405060708090a0b0c0d0e0f10\"}"
    "]}}";

}  // namespace

JSFS_TEST(FindEidByDeviceMatch)
{
    const std::string path = WriteTemp("match", kRootInfo);
    std::vector<uint8_t> eid;
    Status s = FindEidByDevice(path, 0, &eid);
    JSFS_CHECK(s.IsOk());
    JSFS_CHECK_EQ(eid.size(), static_cast<size_t>(32));
    JSFS_CHECK_EQ(eid[0], 0x00);
    JSFS_CHECK_EQ(eid[15], 0xff);

    std::vector<uint8_t> eid1;
    JSFS_CHECK(FindEidByDevice(path, 1, &eid1).IsOk());
    JSFS_CHECK_EQ(eid1[0], 0xff);
    JSFS_CHECK_EQ(eid1[15], 0x00);

    std::vector<uint8_t> eid7;
    JSFS_CHECK(FindEidByDevice(path, 7, &eid7).IsOk());
    JSFS_CHECK_EQ(eid7[0], 0x01);
    JSFS_CHECK_EQ(eid7[15], 0x10);
    ::unlink(path.c_str());
}

JSFS_TEST(FindEidByDeviceMissing)
{
    const std::string path = WriteTemp("missing", kRootInfo);
    std::vector<uint8_t> eid;
    Status s = FindEidByDevice(path, 5, &eid);
    JSFS_CHECK_EQ(s.code(), Code::Enoent);
    ::unlink(path.c_str());
}

JSFS_TEST(FindEidByDeviceFileMissing)
{
    std::vector<uint8_t> eid;
    Status s = FindEidByDevice("/tmp/jsfs_eid_no_such_file.json", 0, &eid);
    JSFS_CHECK_EQ(s.code(), Code::Enoent);
}

JSFS_TEST(FindEidByDeviceMalformedEid)
{
    const std::string path = WriteTemp(
        "malformed",
        "{\"device\": [{\"device_id\": 0, \"addr_type\": [\"EID\"], \"addr\": \"zz1122\"}]}");
    std::vector<uint8_t> eid;
    Status s = FindEidByDevice(path, 0, &eid);
    JSFS_CHECK_EQ(s.code(), Code::Einval);
    ::unlink(path.c_str());
}

JSFS_TEST(FindEidByDeviceNoEidEntry)
{
    const std::string path = WriteTemp(
        "noeid",
        "{\"device\": [{\"device_id\": 0, \"addr_type\": [\"IP\"], \"addr\": \"1.2.3.4\"}]}");
    std::vector<uint8_t> eid;
    Status s = FindEidByDevice(path, 0, &eid);
    JSFS_CHECK_EQ(s.code(), Code::Enoent);
    ::unlink(path.c_str());
}

JSFS_TEST(DefaultRootInfoPathEnv)
{
    ::setenv("JSFS_EID_CONF", "/tmp/custom_rootinfo.json", 1);
    JSFS_CHECK(jsfs::pool::DefaultRootInfoPath() == "/tmp/custom_rootinfo.json");
    ::unsetenv("JSFS_EID_CONF");
    JSFS_CHECK(jsfs::pool::DefaultRootInfoPath() == "/etc/hccl_rootinfo.json");
}

JSFS_TEST_MAIN()
