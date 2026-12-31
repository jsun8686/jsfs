# JSFS 用户使用指南

本指南面向 JSFS 的部署运维人员与应用开发者，覆盖安装、集群部署、应用接入、配置与故障处理。系统设计与内部实现详见《软件设计方案》（`docs/design_jsfs.md`，不随包分发）。

## 1. 产品简介

JSFS 是面向昇腾 NPU 集群的共享内存文件系统：以 GVA（全局虚拟地址）统一编址的单池为存储底座，host 侧经 FUSE 提供 POSIX 文件语义，NPU 侧训练/推理进程经 SDK 以批量段表直驱数据面，稳态 I/O 零控制面、零 host 拷贝。

集群常驻三个服务：

| 组件 | 进程 | 默认端口 | 职责 |
| --- | --- | --- | --- |
| 控制面服务 | jsfs_store | 7788 | KV 记录、成员、锁、缓存失效发布 |
| 池服务 | jsfs_poold | 7789 | 池生命周期、rank 租约分配、空间集中分配 |
| FUSE daemon | jsfs_daemon | —（每挂载点一实例） | POSIX 语义、元数据权威读写 |

应用侧两条接入路径：

- **Host POSIX 应用**：直接对挂载点做 open/read/write 等文件操作；
- **训练/推理进程（NPU 数据面）**：链接 `libjsfs_client`（C SDK）或 `import jsfs`（Python SDK），经 submit/commit 批量递交。

## 2. 环境要求

| 项 | 要求 |
| --- | --- |
| 硬件 | 昇腾服务器/超节点（A2/A3/A5 等支持 Device RDMA / Device UB 的机型）；x86_64 Linux 可做功能验证（simu 后端） |
| 操作系统 | Linux，glibc ≥ 2.28（aarch64 优先） |
| CANN | 仅真机数据面（mf 后端）需要，≥ 9.2.1（含 asccomm 头） |
| FUSE | libfuse3（lowlevel，构建需 fuse3 pkg-config / libfuse3-dev），/dev/fuse 可读写 |
| Python | 3.x + pip3（使用 Python SDK 时）；从源码构建还需 python3-dev + pybind11 |

FUSE 挂载是 host POSIX 路径的唯一入口且文件创建依赖 jsfs_daemon，libfuse3 为部署必装项：configure 阶段 fuse3 缺失直接报错终止。JSFS_WITH_PYTHON 默认 ON，python3-dev 或 pybind11 缺失同样报错终止（显式 `-DJSFS_WITH_PYTHON=OFF` 可跳过 Python 组件）。pybind11 经 `python3 -m pybind11 --cmakedir` 发现（与当前解释器配套，apt 或 pip 安装均可）；Python ≥ 3.12 时要求 pybind11 ≥ 2.11.2（`python3 -m pip install 'pybind11>=2.11.2'`）。

容器环境注意：若 PID 1 非 systemd（如 sleep/ bash 入口点），脚本方式启动的 jsfs_daemon 退出后会以僵尸进程残留（PID 1 不收尸），umount/teardown 脚本已按进程状态判定不受影响；长期运行建议以 systemd 单元或 `docker run --init` 方式部署。

Python 绑定以 wheel 分发，其 ABI 标签与构建机 Python 版本绑定（如 cp310 对应 Python 3.10）。安装机 Python 版本不一致时 wheel 会跳过安装，需在目标机安装 pybind11 与编译器后从源码构建（`python/` 目录，`JSFS_BUILD=<构建目录> python3 -m pip wheel .`）。

## 3. 获取与安装

### 3.1 安装包安装

发布物为自解压包 `jsfs-<版本>_<os>_<arch>.run`：

```bash
chmod +x jsfs-1.0.0_linux_aarch64.run
./jsfs-1.0.0_linux_aarch64.run
```

安装选项：

| 选项 | 说明 |
| --- | --- |
| `--install-path=<绝对路径>` | 安装到指定目录（默认 `/usr/local/jsfs`） |
| `--no-check` | 跳过架构/OS 校验 |
| `--skip-wheel` | 跳过 Python wheel 安装 |
| `--uninstall` | 卸载 |

安装结果：`/usr/local/jsfs/<version>/`（bin、lib64、include、deploy、script、docs、wheel），`latest` 符号链接指向当前版本，`set_env.sh` 导出环境：

```bash
source /usr/local/jsfs/set_env.sh
# JSFS_HOME=/usr/local/jsfs/latest
# LD_LIBRARY_PATH 增加 $JSFS_HOME/lib64，PATH 增加 $JSFS_HOME/bin
```

卸载：`./jsfs-<...>.run --uninstall`。

### 3.2 源码构建

```bash
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
```

构建选项：

| 选项 | 默认 | 说明 |
| --- | --- |
| JSFS_WITH_MF | OFF | 编译 NPU 设备数据面（需 ASCEND_HOME_PATH 环境指向 CANN） |
| JSFS_WITH_PYTHON | ON | 构建 Python 绑定模块（需 python3-dev + pybind11） |
| JSFS_BUILD_TESTS | ON | 构建测试 |
| SOC_VERSION | ascend950pr_9599 | AscendC kernel fatbin 目标芯片型号（`-D SOC_VERSION=` 可覆盖；板型经 `npu-smi info -t board -i <id>` 确认） |

无卡环境（含 WSL）默认以 simu 后端（FAR 化 + TCP 通道）完成全部功能链路验证；真机加 `-DJSFS_WITH_MF=ON` 激活设备数据面。

## 4. 集群部署

### 4.1 部署顺序

```
jsfs_store（7788） → jsfs_poold（7789） → mkfs（首次格式化+注册） → jsfs_daemon（每挂载点）
```

可执行 `deploy/cluster/bootstrap.sh` 一键拉起前两步并可选执行 mkfs：

```bash
JSFS_FSID=0x1234ABCD JSFS_WORLD=4 JSFS_DRAM=536870912 JSFS_HBM=268435456 \
    bash deploy/cluster/bootstrap.sh
```

| 环境变量 | 默认 | 说明 |
| --- | --- | --- |
| JSFS_STORE_HOST / JSFS_STORE_PORT | 127.0.0.1 / 7788 | store 监听 |
| JSFS_POOLD_HOST / JSFS_POOLD_PORT | 127.0.0.1 / 7789 | poold 监听 |
| JSFS_FSID | — | 非空时执行 mkfs |
| JSFS_WORLD / JSFS_DRAM / JSFS_HBM | 1 / 536870912 / 0 | 池参数（字节数） |
| JSFS_DATA_DIR | /dev/shm | 池文件目录 |
| JSFS_BIN_DIR | 脚本相对 build 目录 | 二进制查找目录 |

### 4.2 手动格式化（mkfs）

```bash
jsfs_mkfs --fsid 0x1234ABCD --world 4 --dram 536870912 --hbm 268435456 \
    --backend simu --store 127.0.0.1:7788 --poold 127.0.0.1:7789
```

| 参数 | 必填 | 说明 |
| --- | --- | --- |
| --fsid | 是 | 文件系统实例标识（hex） |
| --store | 是 | store 地址 host:port |
| --poold | 是 | poold 地址 host:port |
| --world | 否 | rank 数（默认 1） |
| --dram / --hbm | 否 | 每 rank host/device 带容量（字节，2MiB 对齐） |
| --backend | 否 | simu（默认）或 mf |

### 4.3 挂载与卸载

```bash
jsfs-mount.sh --fsid 0x1234ABCD --mount /mnt/jsfs --store 127.0.0.1:7788
jsfs-umount.sh --fsid 0x1234ABCD        # 或 --mount /mnt/jsfs
```

daemon 的 rank 经 poold 自动分配，无需指定。多挂载点重复执行 mount 即可，各挂载点元数据一致性由控制面保证。

### 4.4 systemd 托管

安装包内含三个单元（`deploy/systemd/`），EnvironmentFile 统一放 `/etc/jsfs/`：

| 单元 | EnvironmentFile | 关键变量 |
| --- | --- | --- |
| jsfs-store.service | /etc/jsfs/store.env | JSFS_STORE_HOST、JSFS_STORE_PORT |
| jsfs-poold.service | /etc/jsfs/poold.env | JSFS_POOLD_HOST、JSFS_POOLD_PORT |
| jsfs-daemon@\<fsid\>.service | /etc/jsfs/daemon-\<fsid\>.env | JSFS_MOUNT、JSFS_STORE |

```bash
systemctl enable --now jsfs-store jsfs-poold
systemctl enable --now jsfs-daemon@0x1234abccd.service
```

### 4.5 状态与清理

```bash
jsfs-status.sh --store 127.0.0.1:7788    # store/daemon/pool 文件一览
deploy/cluster/teardown.sh --purge       # 停 daemon/store/poold 并清池文件
bash deploy/deploy_selftest.sh           # 全链路自验（拉起→挂载→写读→卸载）
```

## 5. 应用开发

### 5.1 Host POSIX 路径

挂载点即普通文件系统：open/read/write/truncate/rename/symlink/unlink/readdir 可用，direct_io 语义（不经页缓存）。同文件并发写须由应用自行串行（单写契约，见 §9）。

### 5.2 C SDK

头文件 `jsfs.h`（`-I$JSFS_HOME/include`），链接 `-ljsfs_client`（`-L$JSFS_HOME/lib64`）。完整可编译示例见 `examples/c_example.c`（仓库源码目录），编译命令：

```bash
g++ -std=c++11 -Iinclude examples/c_example.c -o c_example \
    -Lbuild/src/client -ljsfs_client
```

**用户内存模型**：递交段的本端地址不经过 JSFS 分配——用户使用自己的内存（malloc 的 host buffer / aclrtMalloc 的 HBM / tensor 本身），先注册，递交时直接填该指针；地址翻译（池编址 GVA ↔ 实际地址）由系统内部完成，用户无感知。

API（10 函数）：

| 函数 | 语义 |
| --- | --- |
| jsfs_init(cfg) / jsfs_uninit() | 进程加入/退出文件系统；cfg 填 fsid 与 store_url（必填） |
| jsfs_register_buffer(ptr, size, type) | 注册用户内存（type：JSFS_ADDR_HOST=DRAM / JSFS_ADDR_DEVICE=HBM）；注册不签发地址，递交时填该指针本身 |
| jsfs_unregister_buffer(ptr) | 注销注册 |
| jsfs_open(path, flags, NULL, &file) | 打开已有文件（READ/WRITE/STRICT 组合）；文件须先经 FUSE 路径创建 |
| jsfs_close(file, 0) | 关闭并处理未提交写事务 |
| jsfs_submit(file, batch, stream) | 批量段递交；batch.addr_type 声明本端缓冲类型（JSFS_ADDR_GVA=0 默认 / HOST / DEVICE），段内 local_addr 按批级类型解释 |
| jsfs_prepare_write(file, off, len) | 写阶段一：分配空间并授权写窗口 |
| jsfs_commit(file, 0) | 写阶段二：发布数据与元数据；返回 0 才代表写事务完成 |
| jsfs_refresh(file, expected) | 文件被外部修改后刷新计划（ESTALE 后调用） |

典型写序列：`malloc/aclrtMalloc → register_buffer(HOST/DEVICE) → 填数据 → open → prepare_write → submit(写段, addr_type=HOST/DEVICE) → commit → close`；典型读序列：`register_buffer → open → submit(读段) → 直接读缓冲 → close`。段的远端端点（文件数据）恒为池内地址，由 SDK 编译，用户只管本端缓冲。

错误码（15 个）：JSFS_OK=0、ESTALE=1、EPERM_WRITE=2、ENOSPC=3、EIO=4、ETIMEDOUT=5、EAGAIN=6、ENODEV=7、EBUSY=8、EINVAL=9、EINTERNAL=10、EEXISTS=11、ENOENT=12、ENOTDIR=13、ENOSYS=14。处理规则：ESTALE 停止旧 I/O 并 refresh；EPERM_WRITE 先 prepare_write；ETIMEDOUT 可同参数重试；EAGAIN 重读元数据。

### 5.3 Python SDK

C 原语的 1:1 薄封装（无组合糖），递交路径零数据拷贝（段表直接引用 Python 缓冲对象）：

```bash
pip3 install jsfs-<...>.whl
```

```python
import jsfs

jsfs.init(fsid=0x1234ABCD, store_url="127.0.0.1:7788")
buf = bytearray(size)
jsfs.register_buffer(buf, jsfs.ADDR_HOST)

f = jsfs.open("/train.bin", jsfs.OPEN_READ | jsfs.OPEN_WRITE)
jsfs.prepare_write(f, offset, length)
jsfs.submit(f, [(offset, buf, 0, length, 1)], jsfs.ADDR_HOST)
jsfs.commit(f)
jsfs.submit(f, [(offset, buf, 0, length, 0)], jsfs.ADDR_HOST)
jsfs.close(f)
jsfs.unregister_buffer(buf)
jsfs.uninit()
```

模块级函数镜像 C 原语；`submit` 段为 `(file_offset, buffer, 缓冲内偏移, size, is_write)` 元组列表，buffer 支持 numpy 数组 / bytearray / bytes（buffer 协议）；错误以 RuntimeError 抛出。完整示例见 `examples/py_training.py`。类文件易用接口（read/write 糖）为后续迭代项。

## 6. 配置参考

### 6.1 运行时环境变量（真机 mf 数据面）

| 变量 | 必填 | 默认 | 说明 |
| --- | --- | --- | --- |
| JSFS_DEVICE_ID | 是 | — | 进程绑定的 NPU 物理卡号 |
| JSFS_MF_FATBIN | 是 | — | AIV kernel fatbin 路径 |
| JSFS_RT_LIB | 否 | libascendcl.so | libascendcl 路径 |
| JSFS_HCOMM_LIB | 否 | libhcomm.so | libhcomm 路径 |
| JSFS_EID_CONF | 否 | /etc/hccl_rootinfo.json | rootinfo 路径覆盖（按 device_id 取本进程 EID） |
| JSFS_MF_BLOCKDIM | 否 | 8 | kernel block 维度 |
| JSFS_MF_LINK_TIMEOUT_MS | 否 | 60000 | 通道建链超时 |

simu 后端（功能验证）无需以上任何变量。

### 6.2 EID 来源

唯一来源为 /etc/hccl_rootinfo.json（或 JSFS_EID_CONF 覆盖路径）：按 JSFS_DEVICE_ID 匹配 device 条目取本进程 EID；join poold 时完成链路身份交换，文件系统侧无感。

## 7. 性能测量

```bash
jsfs_bench --fsid 0x1234ABCD --store 127.0.0.1:7788 --suite copy,meta --rounds 5
jsfs_bench --fsid 0x1234ABCD --store 127.0.0.1:7788 --suite fuse --mount /mnt/jsfs
jsfs_bench ... --csv result.csv
```

| suite | 口径 |
| --- | --- |
| copy | 引擎批量拷吞吐（段递交路径） |
| meta | Lookup/ReadBlock 延迟分位 |
| fuse | 顺序读写带宽与小 IO 延迟（须 --mount） |

## 8. 故障处理

| 故障 | 表现 | 处理 |
| --- | --- | --- |
| jsfs_store 失效 | 锁与缓存失效提示停止；读写功能正常（probe 降级） | 重启进程（systemd 自动）；正确性不受影响 |
| jsfs_poold 失效 | 新进程加入、新空间分配失败；已挂载与稳态读不受影响 | 重启进程；rank 租约超时自动回收 |
| jsfs_daemon 崩溃 | 该挂载点 IO 错误 | systemd 自动重启重挂；其他节点不受影响 |
| NPU 卡失效 | 该卡队列失败 | 换卡/重启进程；已发布数据不受影响 |
| 池空间不足（ENOSPC） | 分配失败 | 扩池（重建更大 dram/hbm）或清理数据 |

观察入口：`jsfs-status.sh`、各进程 stderr 日志、jsfs_bench 对比基线。

## 9. 使用限制

- **内存易失**：池内容掉电即失，需持久化的数据由应用复制到外部介质；
- **数据单副本**：rank 失效其上数据块丢失，副本策略由上层负责；
- **元数据单副本**：元数据块损坏即该文件元数据丢失（CRC 校验可检测）；
- **单写契约**：同一文件的并发写行为未定义，应用须保证同一文件同一时刻只有一个写者；
- **SDK 打开的文件须先经 FUSE 挂载路径创建**（元数据创建归 daemon）。

## 10. 附录

### 10.1 端口清单

| 端口 | 服务 |
| --- | --- |
| 7788 | jsfs_store（--port 可改） |
| 7789 | jsfs_poold（--port 可改） |

### 10.2 安装树布局

```
/usr/local/jsfs/
├── <version>/          当前版本
│   ├── bin/            jsfs_daemon jsfs_store jsfs_poold jsfs_mkfs jsfs_bench
│   ├── lib64/          libjsfs_client.so
│   ├── include/        jsfs.h
│   ├── deploy/         挂载/状态/编排脚本 + systemd 单元
│   ├── script/         install/uninstall
│   ├── docs/           本指南
│   └── wheel/          Python wheel（构建机含 pybind11 时）
├── latest -> <version>
└── set_env.sh
```

### 10.3 池资源

FAR 模型下池资源（host 段 + HBM）集中由 jsfs_poold 进程供给，客户端不维护本地池文件；simu 后端数据经 poold TCP 通道承载，mf 后端数据经设备通道直达 FAR。池生命周期随 poold 进程（`teardown.sh --purge` 停服务并释放）。
