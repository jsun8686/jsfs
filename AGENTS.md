# JSFS

GVA 统一编址共享内存文件系统。设计文档：`docs/design_jsfs.md`。

## 构建与测试（WSL2）

```bash
wsl -e bash -lc "cd /mnt/d/code/jsfs && cmake -S . -B build && cmake --build build -j && ctest --test-dir build --output-on-failure"
```

- 默认全链路（mkfs/daemon/SDK）走 `mf_adapter` host 轮（自研轻量池，零外部依赖）
- `JSFS_WITH_MF=ON` + `ASCEND_HOME_PATH`（含 asccomm 头）：编译 AIV kernel fatbin 并激活 `JSFS_MF_CANN` 实体路径（单 endpoint + `make_multi_channel_handle` 共享 Jetty 多通道，链接 libascendcl）
- 设备轮 host 代码默认零 CANN 依赖编译（dlsym 回退通道路径）；运行时 `JSFS_MF_DEVICE=1` 开启（`JSFS_MF_FATBIN`/`JSFS_RT_LIB`/`JSFS_HCOMM_LIB`/`JSFS_EID_CONF`/`JSFS_DEVICE_ID` 配置，详见设计文档 §4.2.3）
- `posix_shm_adapter` 仅作单测回归参照（池文件名 `jsfs_shm_<fsid>`）
- SDK bootstrap 双模式：`store_url`（`host:port`）连 jsfs_store 读 `pool:<fsid>` 记录（`data_dir|super_a`）；未配置时 `JSFS_RANK`（默认 1）、`JSFS_DATA_DIR`（默认 /dev/shm）；daemon `--store` 时同记录直取挂载信息（免 locator 文件）
- 分布式锁不对外暴露：`jsfs.h` 无 lock API；daemon 元数据写路径（mknod/mkdir/unlink/rmdir/rename/setattr）内部经 LEASE+fencing 加 EX 锁（父目录/文件 ino，冲突抖动重试后 EAGAIN）；无 store 时跳过锁（单写契约兜底）
- 失效链路统一走 store watch（无 daemon 互联）：SDK commit / daemon 写完成（Invalidator 异步队列去抖合并）发布 `inval:<fsid>:<ino>`
- `JSFS_EID_CONF` 兼容平文本（每行 32 hex、按 rank 序）与 hccl_rootinfo.json
- Python 绑定（M5-C）：`JSFS_WITH_PYTHON=ON`（默认，需 python3-dev + pybind11，WSL：`apt install python3-pip python3-pybind11`），产出 `build/python/jsfs*.so`；wheel：`cd python && JSFS_BUILD=<abs build> python3 -m pip wheel . -w dist --no-build-isolation`
- 性能基线（M6）：`jsfs_bench --fsid <id> --suite copy,meta|fuse [--mount dir] [--rounds N] [--csv file]`（copy=引擎吞吐、meta=延迟分位、fuse=带宽）
- 安装分发（M6）：`cmake --install build`（默认前缀重定向到源内 `output/`）；`bash script/build_and_pack.sh` 一键构建+归集+wheel+自解压包（`output/jsfs-<ver>_<os>_<arch>.run`，装至 `/usr/local/jsfs/<version>` + `latest` + `set_env.sh`）
- 部署件（M6）：`deploy/jsfs-mount.sh|--fsid|--mount|--store`、`jsfs-umount.sh`、`jsfs-status.sh`、`cluster/teardown.sh`、systemd 单元（`deploy/systemd/`，EnvironmentFile `/etc/jsfs/*.env`）；自验 `bash deploy/selftest.sh`
- 构建目录：`build/`；单测二进制：`build/tests/test_*`

## 结构

```
include/jsfs.h          唯一对外 C 头（8 函数 + 错误码；无锁 API）
include/store_client.h  控制面 TCP 客户端（C++）
src/common              Gva/Status/layout_codec/log
src/pool                pool_backend.h/pool_registry.h（内部适配接口）
  ├ posix_shm_adapter   /dev/shm 模拟池（单测回归参照）
  └ mf_adapter          自研轻量池：GVA 双带 + 批量段表引擎（host 轮默认编译；AIV 设备轮 JSFS_WITH_MF=ON；device/eid_conf.cc EID 解析）
src/meta                池内权威元数据（M2）
src/control             自研控制面（M5）：frame/kv_lease/store_service/server（jsfs_store bin）/store_client/cluster/lock（daemon 元数据锁）
src/daemon              FUSE daemon（M3）+ invalidator（M5 失效链路，store watch 统一通道 + 异步去抖发布）
src/client              SDK：cabi/fs_client/plan_builder/npu_io/stream_mgr（M4；store_url bootstrap，失效发布随 commit）
python/                 pybind11 模块 + setup.py（wheel）
script/cluster/         bootstrap.sh（拉起 jsfs_store + mkfs 注册）
script/run_pkg_maker/   .run 自解压安装包（run_header/make_run/install/uninstall/selftest）
script/build_and_pack.sh 一键构建+归集+wheel+打包
deploy/                 运行生命周期：mount/umount/status/selftest + systemd + cluster/teardown
examples/               py_training.py（python SDK 示例）
tools/                  mkfs + jsfs_bench（性能基线）
tests/unit              单测；tests/integration FUSE/SDK/控制面/python 互操作测试
```

## 约定

- C++20，模块 include 一层扁平（`src/<mod>/include/`），模块间引用 `#include "<header>.h"`
- 代码不加注释（对外发布规范）
- `jsfs::Gva` 禁止解引用；Host 访问池内存只经 `IPoolBackend::GvaToLocalPtr`（仅本地槽）或 copy 接口
- 对外接口变更须先改 `docs/design_jsfs.md`
