# JSFS

GVA 统一编址共享内存文件系统。设计文档：`docs/design_jsfs.md`；用户使用指南：`docs/user_guide.md`（随 .run 包分发）。

## 构建与测试（WSL2）

```bash
wsl -e bash -lc "cd /mnt/d/code/jsfs && cmake -S . -B build && cmake --build build -j && ctest --test-dir build --output-on-failure"
```

- WSL 全链路（mkfs/daemon/SDK/测试）默认走 `simu` 后端（FAR 模型：poold 持资源段 + TCP 数据通道，backend 取自池记录）；26 项 ctest 全绿（test_mf_pool 与 run_mf_pool_it 按 JSFS_MF_FATBIN/JSFS_DEVICE_ID 门控 SKIP 77）
- 必装依赖缺失一律 FATAL 不静默降级：libfuse3（fuse3 pkg-config，daemon 必需）、python3-dev + pybind11（JSFS_WITH_PYTHON 默认 ON，显式 OFF 可跳）
- `JSFS_WITH_MF=ON` + `ASCEND_HOME_PATH`（含 asccomm 头）：编译 AIV kernel fatbin 并激活 `JSFS_MF_CANN` 实体路径（单 endpoint + `make_multi_channel_handle` 共享 Jetty 多通道，链接 libascendcl）；ON 但未设 ASCEND_HOME_PATH 或 kernel 工具链缺失 FATAL，host 头缺失 WARNING 走 dlsym 通道；SOC_VERSION 默认 `ascend950pr_9599`（`-D SOC_VERSION=` 可覆盖，板型经 `npu-smi info -t board` 确认）；mf 设备轮为真机数据面唯一执行形态（无 host memcpy 回退）
- 设备轮 host 代码零 CANN 依赖编译（dlsym 回退通道路径）；运行时 env：`JSFS_DEVICE_ID`（NPU 物理卡号，mf 必填）、`JSFS_MF_FATBIN`（必填）、`JSFS_RT_LIB`/`JSFS_HCOMM_LIB`/`JSFS_EID_CONF`/`JSFS_MF_BLOCKDIM`/`JSFS_MF_LINK_TIMEOUT_MS`（详见设计文档 §4.2.3）
- 池服务 `jsfs_poold`（独立进程，默认端口 7789）：POOL_CREATE/JOIN/RENEW/LEAVE/ALLOC/INFO；rank = 槽租约（join 自动/指定 + renew ttl/3 保活 + sweep 回收），空间集中分配（GVA 公式编址）；与 jsfs_store（7788，锁/记录/失效/成员）正交
- 用户内存模型：递交段本端地址 = 用户注册内存的实际指针（jsfs_register_buffer 显式 HOST/DEVICE）或池 GVA（jsfs_io_batch_t.addr_type 批级类型，零值=GVA 兼容）；地址翻译在后端内部（v1 host 段编译期；v2 真机 kernel SIMT 翻译，接口不变）；SDK 无 alloc/map 接口、无池内 arena
- FAR 池模型（D12）：资源集中 poold（POOL_CREATE 时 mmap host 段/持卡 HBM），客户端零资源贡献；POOL_READ/WRITE 为通道块原语（meta/bounce 路径），POOL_LINK 实体化（mf Join 上报 rank/device_id/eid，下发 FAR MR 描述符——poold 侧经 halHostRegister→DVA→HcommMemReg→HcommMemExport 串联链导出，`CreateFarDevice` dlsym）；EID 唯一来源 `/etc/hccl_rootinfo.json`（`FindEidByDevice` 按 device_id 匹配）；`JSFS_RANK`/`JSFS_DATA_DIR`/`JSFS_BACKEND` 已删，发现唯一入口 = `store_url` → `pool:<fsid>` 记录 4 段 `<空>|super_a|backend|poold_addr`
- 分布式锁不对外暴露：`jsfs.h` 10 函数；daemon 元数据写路径内部经 LEASE+fencing 加 EX 锁（锁 Release 先删 lease 再收续租线程，renew 线程分片 sleep 可中断）
- 失效链路统一走 store watch（无 daemon 互联）：SDK commit / daemon 写完成（Invalidator 异步队列去抖合并）发布 `inval:<fsid>:<ino>`
- `JSFS_EID_CONF` 兼容平文本（每行 32 hex、按 rank 序）与 hccl_rootinfo.json
- Python 绑定：`JSFS_WITH_PYTHON=ON`（默认，需 python3-dev + pybind11，发现经 `python3 -m pybind11 --cmakedir` 与解释器配套；WSL：`apt install python3-pip python3-pybind11`；Python ≥ 3.12 需 pybind11 ≥ 2.11.2，`python3 -m pip install 'pybind11>=2.11.2'`），产出 `build/python/jsfs*.so`；wheel：`cd python && JSFS_BUILD=<abs build> python3 -m pip wheel . -w dist --no-build-isolation`；模块为 C ABI 原语 1:1 薄封装（init/open/submit/prepare_write/commit/refresh/close + register_buffer/unregister_buffer，无组合糖，递交零拷贝）；`jsfs.init(fsid, store_url)`（rank 经 poold join 自动分配）
- 性能基线：`jsfs_bench --fsid <id> --store host:port --suite copy,meta|fuse [--mount dir] [--rounds N] [--csv file]`
- 安装分发：`cmake --install build`（默认前缀重定向到源内 `output/`）；`bash script/build_and_pack.sh` 一键构建+归集+wheel+自解压包（`output/jsfs-<ver>_<os>_<arch>.run`，装至 `/usr/local/jsfs/<version>` + `latest` + `set_env.sh`）
- 部署件：`deploy/jsfs-mount.sh|--fsid|--mount|--store`、`jsfs-umount.sh`、`jsfs-status.sh`、`cluster/teardown.sh`（含 poold）、systemd 三单元（`deploy/systemd/`：store/poold/daemon@，EnvironmentFile `/etc/jsfs/*.env`）；`deploy/cluster/bootstrap.sh` 拉起 store+poold+mkfs；自验 `bash deploy/deploy_selftest.sh`
- 真机测试入口：`test_mf_pool`（引擎 12 用例，env 门控）、`tests/integration/run_mf_pool_it.sh`（jsfs_poold + 双 `mf_rank_probe` 进程跨 rank 段递交校验）
- 构建目录：`build/`；单测二进制：`build/tests/test_*`

## 结构

```
include/jsfs.h          唯一对外 C 头（10 函数 + 错误码；无锁 API）
src/common              Gva/Status/layout_codec/log
src/pool                pool_backend.h/pool_registry.h（内部适配接口）
  ├ simu_adapter        FAR 化 TCP 通道（原 posix_shm 改名，WSL 全链路默认）
  ├ mf_adapter          NPU 算子直驱数据面（DeviceWheel 设备轮唯一形态；device/eid_conf.cc EID 解析）
  └ pool_service        jsfs_poold（独立进程，端口 7789）：pool_server/poold_client/main
src/meta                池内权威元数据
src/control             自研控制面：frame/kv_lease/store_service（jsfs_store bin）/store_client/cluster/lock
src/daemon              FUSE daemon + invalidator（store watch 失效链路）
src/client              SDK：cabi/fs_client/session/plan_builder/npu_io/stream_mgr
python/                 pybind11 模块 + setup.py（wheel）
script/                 版本生命周期：build_and_pack.sh + run_pkg_maker/（.run 自解压安装包含 jsfs_poold，pkg_selftest.sh 打包自测）
deploy/                 运行生命周期：cluster/{bootstrap,teardown} + mount/umount/status + deploy_selftest.sh + systemd 三单元
examples/               c_example.c（C SDK 示例）+ py_training.py（Python SDK 示例）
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
