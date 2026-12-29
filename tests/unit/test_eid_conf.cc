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
using jsfs::pool::LoadEidConf;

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

JSFS_TEST(EidConfFlatText)
{
    const std::string path = WriteTemp(
        "flat", "00112233445566778899aabbccddeeff\n"
                "ffeeddccbbaa99887766554433221100\n"
                "0102030405060708090a0b0c0d0e0f10\n");
    std::vector<std::vector<uint8_t>> eids;
    Status s = LoadEidConf(path, 3, &eids);
    JSFS_CHECK(s.IsOk());
    JSFS_CHECK_EQ(eids.size(), static_cast<size_t>(3));
    JSFS_CHECK_EQ(eids[0][0], 0x00);
    JSFS_CHECK_EQ(eids[0][15], 0xff);
    JSFS_CHECK_EQ(eids[1][0], 0xff);
    JSFS_CHECK_EQ(eids[1][15], 0x00);
    JSFS_CHECK_EQ(eids[2][0], 0x01);
    JSFS_CHECK_EQ(eids[2][15], 0x10);
    ::unlink(path.c_str());
}

JSFS_TEST(EidConfFlatTextTrailingBlank)
{
    const std::string path = WriteTemp(
        "blank", "\n"
                 "00112233445566778899aabbccddeeff\n"
                 "\r\n"
                 "ffeeddccbbaa99887766554433221100\n"
                 "\n");
    std::vector<std::vector<uint8_t>> eids;
    Status s = LoadEidConf(path, 2, &eids);
    JSFS_CHECK(s.IsOk());
    JSFS_CHECK_EQ(eids.size(), static_cast<size_t>(2));
    JSFS_CHECK_EQ(eids[0][15], 0xff);
    JSFS_CHECK_EQ(eids[1][0], 0xff);
    ::unlink(path.c_str());
}

JSFS_TEST(EidConfFlatTextShort)
{
    const std::string path = WriteTemp("short", "00112233445566778899aabbccddeeff\n");
    std::vector<std::vector<uint8_t>> eids;
    Status s = LoadEidConf(path, 2, &eids);
    JSFS_CHECK(s.IsError());
    JSFS_CHECK(s.code() == Code::Einval);
    ::unlink(path.c_str());
}

JSFS_TEST(EidConfRootInfoJson)
{
    const std::string json =
        "{\n"
        "  \"rank_list\": [\n"
        "    {\n"
        "      \"rank\": 0, \"device_id\": 0,\n"
        "      \"level_list\": [\n"
        "        { \"rank_addr_list\": [\n"
        "          { \"addr_type\": \"IPV4\", \"addr\": \"127.0.0.1\" },\n"
        "          { \"addr_type\": \"EID\", \"addr\": \"00112233445566778899aabbccddeeff\" }\n"
        "        ] }\n"
        "      ]\n"
        "    },\n"
        "    {\n"
        "      \"rank\": 1, \"device_id\": 1,\n"
        "      \"level_list\": [\n"
        "        { \"rank_addr_list\": [\n"
        "          { \"addr_type\": \"EID\", \"addr\": \"ffeeddccbbaa99887766554433221100\" },\n"
        "          { \"addr_type\": \"IPV4\", \"addr\": \"127.0.0.2\" }\n"
        "        ] }\n"
        "      ]\n"
        "    }\n"
        "  ]\n"
        "}\n";
    const std::string path = WriteTemp("json", json);
    std::vector<std::vector<uint8_t>> eids;
    Status s = LoadEidConf(path, 2, &eids);
    JSFS_CHECK(s.IsOk());
    JSFS_CHECK_EQ(eids.size(), static_cast<size_t>(2));
    JSFS_CHECK_EQ(eids[0][0], 0x00);
    JSFS_CHECK_EQ(eids[0][15], 0xff);
    JSFS_CHECK_EQ(eids[1][0], 0xff);
    JSFS_CHECK_EQ(eids[1][15], 0x00);
    ::unlink(path.c_str());
}

JSFS_TEST(EidConfRootInfoJsonWorldMismatch)
{
    const std::string json =
        "{\n"
        "  \"rank_list\": [\n"
        "    { \"device_id\": 0, \"rank_addr_list\": [\n"
        "      { \"addr_type\": \"EID\", \"addr\": \"00112233445566778899aabbccddeeff\" } ] }\n"
        "  ]\n"
        "}\n";
    const std::string path = WriteTemp("json_short", json);
    std::vector<std::vector<uint8_t>> eids;
    Status s = LoadEidConf(path, 2, &eids);
    JSFS_CHECK(s.IsError());
    JSFS_CHECK(s.code() == Code::Einval);
    ::unlink(path.c_str());
}

JSFS_TEST(EidConfMissingFile)
{
    std::vector<std::vector<uint8_t>> eids;
    Status s = LoadEidConf("/tmp/jsfs_eid_nonexistent_conf", 1, &eids);
    JSFS_CHECK(s.IsError());
    JSFS_CHECK(s.code() == Code::Enoent);
}

}  // namespace

JSFS_TEST_MAIN()
