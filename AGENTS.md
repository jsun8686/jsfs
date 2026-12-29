# JSFS

GVA 统一编址共享内存文件系统。设计文档：`docs/design_jsfs.md`。

## 构建与测试（WSL2）

```bash
wsl -e bash -lc "cd /mnt/d/code/jsfs && cmake -S . -B build && cmake --build build -j && ctest --test-dir build --output-on-failure"
```

- WSL 全链路（mkfs/daemon/SDK/测试）默认走 `posix_shm` 后端（backend 取自池记录，经 poold 集中分配）；26 项 ctest 全绿（test_mf_pool 与 run_mf_pool_it 按 JSFS_MF_FATBIN/JSFS_DEVICE_ID 门控 SKIP 77）
- `JSFS_WITH_MF=ON` + `ASCEND_HOME_PATH`（含 asccomm 头）：编译 AIV kernel fatbin 并激活 `JSFS_MF_CANN` 实体路径（单 endpoint + `make_multi_channel_handle` 共享 Jetty 多通道，链接 libascendcl）；mf 设备轮为真机数据面唯一执行形态（无 host memcpy 回退）
- 设备轮 host 代码零 CANN 依赖编译（dlsym 回退通道路径）；运行时 env：`JSFS_DEVICE_ID`（NPU 物理卡号，mf 必填）、`JSFS_MF_FATBIN`（必填）、`JSFS_RT_LIB`/`JSFS_HCOMM_LIB`/`JSFS_EID_CONF`/`JSFS_MF_BLOCKDIM`/`JSFS_MF_LINK_TIMEOUT_MS`（详见设计文档 §4.2.3）
- 池服务 `jsfs_poold`（独立进程，默认端口 7789）：POOL_CREATE/JOIN/RENEW/LEAVE/ALLOC/INFO；rank = 槽租约（join 自动/指定 + renew ttl/3 保活 + sweep 回收），空间集中分配（GVA 公式编址）；与 jsfs_store（7788，锁/记录/失效/成员）正交
- `posix_shm_adapter` 池文件 `jsfs_shm_<fsid>`；`JSFS_RANK`/`JSFS_DATA_DIR`/`JSFS_BACKEND`/`JSFS_MF_DEVICE` 已删，发现唯一入口 = `store_url` → `pool:<fsid>` 记录 4 段 `data_dir|super_a|backend|poold_addr`
- 分布式锁不对外暴露：`jsfs.h` 8 函数；daemon 元数据写路径内部经 LEASE+fencing 加 EX 锁（锁 Release 先删 lease 再收续租线程，renew 线程分片 sleep 可中断）
- 失效链路统一走 store watch（无 daemon 互联）：SDK commit / daemon 写完成（Invalidator 异步队列去抖合并）发布 `inval:<fsid>:<ino>`
- `JSFS_EID_CONF` 兼容平文本（每行 32 hex、按 rank 序）与 hccl_rootinfo.json
- Python 绑定：`JSFS_WITH_PYTHON=ON`（默认，需 python3-dev + pybind11，WSL：`apt install python3-pip python3-pybind11`），产出 `build/python/jsfs*.so`；wheel：`cd python && JSFS_BUILD=<abs build> python3 -m pip wheel . -w dist --no-build-isolation`；`jsfs.init(fsid, store_url)`（rank 经 poold join 自动分配）
- 性能基线：`jsfs_bench --fsid <id> --store host:port --suite copy,meta|fuse [--mount dir] [--rounds N] [--csv file]`
- 安装分发：`cmake --install build`（默认前缀重定向到源内 `output/`）；`bash script/build_and_pack.sh` 一键构建+归集+wheel+自解压包（`output/jsfs-<ver>_<os>_<arch>.run`，装至 `/usr/local/jsfs/<version>` + `latest` + `set_env.sh`）
- 部署件：`deploy/jsfs-mount.sh|--fsid|--mount|--store`、`jsfs-umount.sh`、`jsfs-status.sh`、`cluster/teardown.sh`（含 poold）、systemd 三单元（`deploy/systemd/`：store/poold/daemon@，EnvironmentFile `/etc/jsfs/*.env`）；`script/cluster/bootstrap.sh` 拉起 store+poold+mkfs；自验 `bash deploy/selftest.sh`
- 真机测试入口：`test_mf_pool`（引擎 12 用例，env 门控）、`tests/integration/run_mf_pool_it.sh`（jsfs_poold + 双 `mf_rank_probe` 进程跨 rank 段递交校验）
- 构建目录：`build/`；单测二进制：`build/tests/test_*`

## 结构

```
include/jsfs.h          唯一对外 C 头（8 函数 + 错误码；无锁 API）
include/store_client.h  控制面 TCP 客户端（C++）
src/common              Gva/Status/layout_codec/log
src/pool                pool_backend.h/pool_registry.h（内部适配接口）
  ├ posix_shm_adapter   /dev/shm 池（WSL 全链路默认；Allocate 转发 poold）
  ├ mf_adapter          NPU 算子直驱数据面（DeviceWheel 设备轮唯一形态；device/eid_conf.cc EID 解析）
  └ pool_service        jsfs_poold（独立进程，端口 7789）：pool_server/poold_client/main
src/meta                池内权威元数据
src/control             自研控制面：frame/kv_lease/store_service（jsfs_store bin）/store_client/cluster/lock
src/daemon              FUSE daemon + invalidator（store watch 失效链路）
src/client              SDK：cabi/fs_client/session/plan_builder/npu_io/stream_mgr
python/                 pybind11 模块 + setup.py（wheel）
script/cluster/         bootstrap.sh（store+poold+mkfs 三件套）
script/run_pkg_maker/   .run 自解压安装包（含 jsfs_poold）
script/build_and_pack.sh 一键构建+归集+wheel+打包
deploy/                 运行生命周期：mount/umount/status/selftest + systemd 三单元 + cluster/teardown
examples/               py_training.py（python SDK 示例）
tools/                  mkfs + jsfs_bench + mf_rank_probe（真机双 rank 递交探针）
tests/support/          jsfs_test.h/pool_env.h（in-process PoolHost）/meta_fixture.h
tests/unit              单测（池语义经 in-process PoolServer）
tests/integration       FUSE/SDK/控制面/python 互操作 + it_bench + run_mf_pool_it.sh
```

## 约定

- C++20，模块 include 一层扁平（`src/<mod>/include/`），模块间引用 `#include "<header>.h"`
- 代码不加注释（对外发布规范）
- `jsfs::Gva` 禁止解引用；Host 访问池内存只经 `IPoolBackend::GvaToLocalPtr`（仅本地槽）或 copy 接口
- 对外接口变更须先改 `docs/design_jsfs.md`
