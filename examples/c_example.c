#include <jsfs.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int Fail(const char* what, int32_t rc)
{
    fprintf(stderr, "c_example: %s failed, rc=%d\n", what, rc);
    return 1;
}

int main(int argc, char** argv)
{
    if (argc != 3) {
        fprintf(stderr, "usage: c_example <fsid-hex> <store host:port>\n");
        return 2;
    }
    const unsigned long long fsid = strtoull(argv[1], NULL, 0);

    jsfs_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.struct_size = sizeof(cfg);
    cfg.abi_version = JSFS_ABI_VERSION;
    cfg.fsid = fsid;
    snprintf(cfg.store_url, sizeof(cfg.store_url), "%s", argv[2]);

    int32_t rc = jsfs_init(&cfg);
    if (rc != JSFS_OK) {
        return Fail("jsfs_init", rc);
    }

    const char kPayload[] = "jsfs c example payload 0123456789";
    const uint64_t kOffset = 4096;
    const uint64_t kSize = sizeof(kPayload);

    unsigned char* buf = (unsigned char*)malloc(kSize);
    if (buf == NULL) {
        jsfs_uninit();
        fprintf(stderr, "c_example: malloc failed\n");
        return 1;
    }
    rc = jsfs_register_buffer(buf, kSize, JSFS_ADDR_HOST);
    if (rc != JSFS_OK) {
        free(buf);
        jsfs_uninit();
        return Fail("jsfs_register_buffer", rc);
    }

    jsfs_file_t* file = NULL;
    rc = jsfs_open("/c_example.bin", JSFS_OPEN_READ | JSFS_OPEN_WRITE, NULL, &file);
    if (rc != JSFS_OK) {
        jsfs_unregister_buffer(buf);
        free(buf);
        jsfs_uninit();
        if (rc == JSFS_ENOENT) {
            fprintf(stderr, "c_example: /c_example.bin not found, create it via FUSE mount "
                            "before running this example\n");
        }
        return Fail("jsfs_open", rc);
    }

    memcpy(buf, kPayload, kSize);
    rc = jsfs_prepare_write(file, kOffset, kSize);
    if (rc == JSFS_OK) {
        jsfs_io_seg_t seg;
        memset(&seg, 0, sizeof(seg));
        seg.file_offset = kOffset;
        seg.local_addr = (uint64_t)(uintptr_t)buf;
        seg.size = kSize;
        seg.is_write = 1;
        jsfs_io_batch_t batch;
        memset(&batch, 0, sizeof(batch));
        batch.segs = &seg;
        batch.count = 1;
        batch.addr_type = JSFS_ADDR_HOST;
        rc = jsfs_submit(file, &batch, NULL);
    }
    if (rc == JSFS_OK) {
        rc = jsfs_commit(file, 0);
    }
    if (rc != JSFS_OK) {
        jsfs_close(file, 0);
        jsfs_unregister_buffer(buf);
        free(buf);
        jsfs_uninit();
        return Fail("write path", rc);
    }

    memset(buf, 0, kSize);
    jsfs_io_seg_t seg;
    memset(&seg, 0, sizeof(seg));
    seg.file_offset = kOffset;
    seg.local_addr = (uint64_t)(uintptr_t)buf;
    seg.size = kSize;
    jsfs_io_batch_t batch;
    memset(&batch, 0, sizeof(batch));
    batch.segs = &seg;
    batch.count = 1;
    batch.addr_type = JSFS_ADDR_HOST;
    rc = jsfs_submit(file, &batch, NULL);
    if (rc != JSFS_OK) {
        jsfs_close(file, 0);
        jsfs_unregister_buffer(buf);
        free(buf);
        jsfs_uninit();
        return Fail("jsfs_submit", rc);
    }
    if (memcmp(buf, kPayload, kSize) != 0) {
        jsfs_close(file, 0);
        jsfs_unregister_buffer(buf);
        free(buf);
        jsfs_uninit();
        fprintf(stderr, "c_example: read back mismatch\n");
        return 1;
    }

    rc = jsfs_close(file, 0);
    if (rc != JSFS_OK) {
        jsfs_unregister_buffer(buf);
        free(buf);
        jsfs_uninit();
        return Fail("jsfs_close", rc);
    }
    jsfs_unregister_buffer(buf);
    free(buf);
    jsfs_uninit();

    printf("c_example ok\n");
    return 0;
}
