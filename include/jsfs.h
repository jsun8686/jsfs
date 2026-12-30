#ifndef JSFS_H
#define JSFS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define JSFS_ABI_VERSION 1

#define JSFS_OK 0
#define JSFS_ESTALE 1
#define JSFS_EPERM_WRITE 2
#define JSFS_ENOSPC 3
#define JSFS_EIO 4
#define JSFS_ETIMEDOUT 5
#define JSFS_EAGAIN 6
#define JSFS_ENODEV 7
#define JSFS_EBUSY 8
#define JSFS_EINVAL 9
#define JSFS_EINTERNAL 10
#define JSFS_EEXISTS 11
#define JSFS_ENOENT 12
#define JSFS_ENOTDIR 13
#define JSFS_ENOSYS 14

#define JSFS_OPEN_READ 0x1u
#define JSFS_OPEN_WRITE 0x2u
#define JSFS_OPEN_STRICT 0x4u

#define JSFS_ADDR_GVA 0x0u
#define JSFS_ADDR_HOST 0x1u
#define JSFS_ADDR_DEVICE 0x2u

typedef uint64_t jsfs_ino_t;
typedef struct jsfs_file jsfs_file_t;

typedef struct {
    uint32_t struct_size;
    uint32_t abi_version;
    uint32_t device_id;
    uint32_t flags;
    uint64_t prefetch_bytes;
    void* stream;
    char store_url[256];
    uint64_t fsid;
} jsfs_config_t;

typedef struct {
    uint32_t struct_size;
    uint32_t abi_version;
    uint32_t flags;
} jsfs_open_options_t;

typedef struct {
    uint64_t file_offset;
    uint64_t local_addr;
    uint64_t size;
    uint32_t is_write;
    uint32_t flags;
} jsfs_io_seg_t;

typedef struct {
    const jsfs_io_seg_t* segs;
    uint32_t count;
    uint32_t addr_type;
    uint32_t flags;
} jsfs_io_batch_t;

int32_t jsfs_init(const jsfs_config_t* cfg);
void jsfs_uninit(void);
int32_t jsfs_open(const char* path, uint32_t flags, const jsfs_open_options_t* opt,
                  jsfs_file_t** out);
int32_t jsfs_close(jsfs_file_t* file, uint32_t flags);
int32_t jsfs_submit(jsfs_file_t* file, const jsfs_io_batch_t* batch, void* stream);
int32_t jsfs_prepare_write(jsfs_file_t* file, uint64_t offset, uint64_t length);
int32_t jsfs_commit(jsfs_file_t* file, uint32_t flags);
int32_t jsfs_refresh(jsfs_file_t* file, uint64_t expected_layout);
int32_t jsfs_register_buffer(void* ptr, uint64_t size, uint32_t addr_type);
int32_t jsfs_unregister_buffer(void* ptr);

#ifdef __cplusplus
}
#endif

#endif
