# JSFS 共享内存文件系统软件设计方案

版本：V1.0
作者：jsfs 设计组
日期：2026-12-26
状态：评审稿（评审通过后进入实现）

变更记录：

| 版本 | 日期 | 修改人 | 修改内容 |
| --- | --- | --- | --- |
| V1.0 | 2026-12-26 | jsfs 设计组 | 初稿：完成总体架构、数据结构、接口、流程、容错、测试与排期设计 |

---

## 1. 概述

### 1.1 背景与目标

训练/推理集群中，大模型应用需要一种以内存池为容量载体的共享文件系统：数据天然驻留在池化内存中，NPU 算子可以直驱读写，同时 POSIX 应用可以通过标准 FUSE 挂载访问同一命名空间。

JSFS 的目标：**以 ralloc 单池的 GVA 统一编址为唯一权威存储，池内元数据块即元数据权威，不设中心元数据服务**；FUSE 控制面（host CPU）与 NPU 数据面（AICore 直驱）分离；文件的 inode id 即其元数据块 GVA，元数据寻址退化为一次地址运算。

核心指标：

- 稳态 NPU I/O **零控制面参与**：不经过 FUSE daemon，不发生任何元数据 RPC 或 Host 数据拷贝；
- 普通元数据操作（lookup/getattr/readdir）为 daemon 内 CPU 逻辑直接读写池内块，本地 O(1)、远端一次小拷贝；
- 数据面带宽对齐底座 one-copy 能力（超节点 Device UB / 服务器 Device RDMA 路径，机型 A2/A3/A5 等，以底座实测为准）。

### 1.2 范围

| 维度 | 包含 | 明确不含（边界） |
| --- | --- | --- |
| 文件语义 | 普通文件/目录/符号链接、统一路径命名空间、多节点共享 | 硬链接、mmap、POSIX flock/fcntl 锁、ACL、配额 |
| 元数据 | 池内 Superblock/MetaBlock/目录页/extent 表/slice 分配器/quarantine | 中心元数据服务（MDS）、journal、分片迁移 |
| 数据面 | NPU 直驱（统一设备批量拷贝接口）、Host FUSE 回退 | Host 侧 USRBIO shm ring、数据副本/纠删 |
| 池 | 单 ralloc 池（HOST 窗 + 可选 DEVICE 窗），`IPoolBackend` 抽象 | 多池协同、池级持久化、NVMe 分层（后续版本） |
| 控制面 | 自研 store_service（KV+lease）、集群成员/leader、daemon 元数据写锁、store watch 失效链路 | 强一致分布式文件锁、租户隔离 |
| 可靠性 | 块 CRC + superblock A/B + 重挂载修复扫描；valid bitmap 兼作数据崩溃标记 | 掉电持久化（池为易失介质，由上层负责） |
| 接口 | C 单头（`include/jsfs.h`）+ Python wheel（`python/`） | 其他语言绑定 |

### 1.3 设计原则

1. **数据与元数据同源**：一切权威状态都在池内 GVA 块上；任何进程（daemon/SDK/NPU）读到的都是同一份字节。
2. **控制面自定义、数据面借底座**：文件系统语义（目录树、锁、成员、失效）由 JSFS 自研协议实现，不复用 ralloc 内部控制协议；数据搬运完全交由池的 copy 引擎。
3. **正确性不依赖可选组件**：控制面（锁/失效 hint）全部可降级，挂掉后系统靠 probe 验证照常工作。
4. **解耦可测**：模块间只通过内部适配接口交互；无真机时整条元数据/daemon 链路跑在 `simu_adapter` 上（TCP 通道）。
5. **快路径零解释**：open 时把元数据"编译"成平坦段表，稳态 submit 只组装递交。

### 1.4 术语与缩略词

| 术语 | 含义 |
| --- | --- |
| GVA | Global Virtual Address，池统一编址；JSFS 中 inode_id 即元数据块 GVA（uint64 透传值） |
| DVA | 设备侧地址（HBM）；用户 tensor buffer 地址（local_dva）以 DVA 表达 |
| 单池 | JSFS 专用的一个 ralloc pool（固定 pool id），含 HOST 窗（DRAM）与可选 DEVICE 窗（HBM） |
| slice | 一次 ralloc extend 获得的 2MiB 对齐大段；发起 daemon 独占其内子分配权 |
| MetaBlock | 文件/目录的 4KiB 元数据块，其起始 GVA 即 inode_id |
| extent | 文件逻辑 chunk（默认 2MiB）到数据块 {data_gva, owner_rank} 的映射记录 |
| generation / dir_version / layout_version | 块代次 / 目录版本 / 文件布局版本；probe 验证三要素 |
| probe | 对权威块头三要素的小读取（本地为一次解引用，远端为 ≤128B 拷贝） |
| 分层验证 | JSFS 缓存一致性模式：本地块逐次 probe；远端块 TTL-first + 可选后台 probe；控制操作永远重验证 |
| 内部适配接口 | Adapter Interface；模块间解耦的接口层（如 IPoolBackend / IControlStore），仅仓库内可见、不对外安装 |
| quarantine | 已释放地址的强制隔离期；V1 中 inode GVA 永久不复用 |
| prepare / commit | NPU 写两阶段：布局预留（写前）/ 元数据发布（写后） |
| store_service | JSFS 自研轻量 KV+lease 服务，控制面底座 |
| fencing token | 锁的单调令牌，防旧持有者复活写入 |
| bounce 缓冲 | FUSE 回退路径中已注册的 Host DRAM 中转缓冲 |
| NEAR / FAR | ralloc 角色：NEAR 消费内存（daemon/训练进程），FAR 贡献内存 |
| 平坦段表 | open 编译产物：按 chunk 排序的四组数组就绪形态（sources/destinations/data_sizes/batch_size） |

---

## 2. 需求分析

### 2.1 用户约束与设计应对

| ID | 用户约束 | 设计应对 |
| --- | --- | --- |
| C1 | 跨多卡多节点共享统一命名空间 | 单池 GVA 全组一致；目录页/extent 全 GVA 引用，任意节点可寻址 |
| C2 | 同一文件同一时刻单写者（应用契约）；目录级跨 daemon 互斥由元数据写锁防护 | 正确性按契约设计（文件读写不加锁）；目录互斥经 lease+fencing 由 daemon 内部调用 |
| C3 | 元数据权威在池内、无中心服务 | MetaBlock 即权威；更新=直接写池内块；无 journal、无 RPC |
| C4 | daemon 可保留缓存但须注意时效性 | 分层验证：本地块逐次 probe（免费）；远端块 TTL-first + 可选后台 probe；控制操作永远重验证；strict 模式可选 |
| C5 | ralloc 单池 | FS 固定 pool id，`create(maxDram, maxHbm)` 双窗一次建齐；规避多池搁置问题 |
| C6 | 元数据全 GVA 引用、NPU 可直读解析 | 定长小端字节布局、无 Host 指针字段、无序列化框架 |
| C7 | FS 与内存池解耦 | `IPoolBackend` 内部适配接口；mf_adapter/simu_adapter + mf_adapter 双实现；上层代码不见 mf 头文件 |
| C8 | FS 自定义控制面链路 | 自研 store_service + cluster + lock，协议与传输全部 JSFS 自有；daemon 之间不互联 |
| C9 | 不感知 CANN 版本，mf 由用户安装部署 | 公开头零 CANN 依赖（stream 为 `void*`）；JSFS_WITH_MF=ON 时仅做链接期依赖检查 |

### 2.2 典型业务场景

| 场景 | 特征 | 关键设计 |
| --- | --- | --- |
| 训练样本加载 | 多节点读同一批文件，打开后布局稳定 | open 一次编译 extent plan 为平坦段表；稳态 submit 零控制面；负缓存短 TTL |
| checkpoint 写出 | 大文件顺序追加 | 顺序追加走 valid_length 快路径；一次 prepare/commit 覆盖多批 submit |
| KVCache / 中间产物 | 高 churn 小文件 | 小文件内联 extent + 小目录内联目录项；slice 高水位预取 |
| 通用 POSIX | cp/cat/ls 等 Host 应用 | FUSE 内核路径 + daemon 同步写；direct_io 挂载 |

### 2.3 功能需求

| ID | 需求 | 要点 |
| --- | --- | --- |
| FR-001 | 多节点共享同一 fsid | 统一 inode_id（=GVA）；跨节点 probe 后可见性一致 |
| FR-002 | 路径解析与目录操作 | lookup 名称比较完整比较（哈希仅加速）；readdir 稳定 cookie |
| FR-003 | 元数据操作全集 | create/mkdir/unlink/rmdir/rename/symlink/truncate/getattr/setattr/statfs |
| FR-004 | GVA inode 标识 | inode_id = MetaBlock 起始 GVA；0/1 保留；root 使用格式化时分配的合法 GVA，经 superblock 获取 |
| FR-005 | daemon 缓存 | dentry/negative/inode/目录页/extent plan 多级缓存 + probe 验证 + TTL + LRU |
| FR-006 | NPU 打开注册 | open 完成：解析→校验→plan 编译→段表就绪→会话登记 |
| FR-007 | NPU 读 | 任意 offset/长度批量提交；跨 chunk/跨 rank 分段；空洞零段不发远端读 |
| FR-008 | NPU 写两阶段 | prepare 预留布局后 submit 才放行写段；commit 发布 size/mtime/valid |
| FR-009 | Host FUSE 回退 | read/write 经 bounce 缓冲与池 copy 完成；与 Native 元数据一致 |
| FR-010 | 空间管理 | slice 所有权子分配器；2MiB 数据块/4KiB 元数据槽/16KiB 页；quarantine |
| FR-011 | 控制面 | store_service（CAS/lease/watch）、成员心跳、leader 选举、store watch 失效链路 |
| FR-012 | 元数据锁 | lease/fencing token；daemon 内部使用，文件读写不互斥 |
| FR-013 | 权限检查 | uid/gid/mode 在 open/create/unlink 等控制操作中执行 |
| FR-014 | 修复工具 | mkfs/repair/bench 三口径基准 |
| FR-015 | Python 接口 | 与 C ABI 一一对应的 pybind11 wheel |

### 2.4 非功能需求

| 类别 | 要求 |
| --- | --- |
| 时延 | 本地元数据操作 < 1µs（直接解引用）；远端 probe/页拷贝 5~20µs；稳态 NPU submit 无控制面时延 |
| 吞吐 | NPU 直驱带宽对齐底座 one-copy 路径（机型相关：A2/A3/A5 等，以底座实测为准） |
| 可见性 | 本地元数据强一致；远端普通查询有界陈旧（≤TTL）；open/prepare/commit 永远重验证 |
| 可靠性 | 元数据块 torn write 由 CRC 检出；superblock A/B 可选新；重挂载修复扫描 |
| 可扩展 | FAR rank 扩容后新分配优先落新 rank；分片（如引入）为后续版本 |
| 可观测 | 元数据/Host 回退/NPU 三口径指标分离；一次写事务全程 tracing |

### 2.5 输入输出约束

- ralloc 所有分配尺寸 2MiB 对齐（`SMEM_RALLOC_SIZE_ALIGNMENT`）；JSFS 数据 chunk 默认 2MiB，元数据槽 4KiB、页 16KiB 为池内子分配。
- **GVA 禁止 CPU 解引用**（底座契约）：Host 访问池内存一律经由 `IPoolBackend::GvaToLocalPtr`（仅本地槽返回有效指针）或 copy 引擎。
- 单进程只能加入一个 ralloc 池（底座现状）：JSFS 池即该进程唯一的池；训练进程的 tensor 分配与文件数据共享该池。
- 设备批量拷贝统一使用 `DeviceBatchDesc` 四组数组（sources/destinations/data_sizes/batch_size）：整体递交，传输方向由后端按段地址自动判定，读写段允许混合，单批段数超限由引擎分轮递交。
- 应用契约：同一文件同一时刻至多一个写操作者（文件读写不加锁）；目录级跨 daemon 并发写由 daemon 元数据写锁防护；违反契约的并发行为未定义（文档明示）。

### 2.6 POSIX 子集

支持：create/mkdir/unlink/rmdir/rename（含跨目录）/symlink/truncate/readdir/getattr/setattr/statfs。
不支持：硬链接、mmap、flock/fcntl 锁、ACL、atime 更新（挂载默认 noatime 语义）。
挂载建议：`direct_io`，`entry_timeout/attr_timeout/negative_timeout` 由 daemon 按 TTL 上界下发。

---

## 3. 总体方案

### 3.1 总体架构

```mermaid
graph TB
    subgraph Node["访问节点（NEAR，每节点）"]
        subgraph User["应用"]
            PY["训练/推理进程<br/>import jsfs / 链接 libjsfs_client"]
            POSIX["Host POSIX 应用"]
        end
        SDK["client 模块<br/>C ABI + plan 编译 + 批量递交"]
        D["FUSE daemon<br/>inode_cache(分层验证) + fuse_ops + data_host"]
        CP["control 模块<br/>cluster + lock"]
        FUSE["/dev/fuse"]
    end

    subgraph FarNode["FAR 节点（jsfs_poold）"]
        PD["jsfs_poold<br/>池服务：池生命周期/rank 租约/block 发号"]
        FR["FAR 资源供给<br/>host DRAM 段 + HBM（持卡 aclrtMalloc）<br/>MR 注册 + EID endpoint"]
        SS["store_service<br/>KV+lease（独立进程）"]
    end

    subgraph Pool["JSFS 单池（固定 pool id）"]
        HW["HOST 窗（FAR 端 DRAM 段）<br/>superblock / MetaBlock / 目录页 / 数据块"]
        DW["DEVICE 窗（FAR 端 HBM，可选）<br/>热数据块"]
    end

    PY --> SDK
    POSIX --> FUSE --> D
    SDK --> CP
    D --> CP
    SDK --> CH["Jetty 通道（持卡，star 直达 FAR）"]
    D --> CH
    SDK --> PD
    D --> PD
    CP --> SS
    CH --> FR
    PD --> FR
```

- **控制面 = host CPU**：元数据操作全部是 daemon/SDK 内 CPU 逻辑经池通道对 FAR 端块的读写，无 MDS、无元数据 RPC。
- **数据面 = NPU 直驱（star 拓扑）**：训练进程/daemon（NEAR 端持卡）经 Jetty 通道单边递交直达 poold（唯一 FAR 对端），host 只入队，异步由 stream 表达；用户 host 内存经 MR 注册由 kernel DMA 直读。
- **池服务 = jsfs_poold（FAR 端）**：池生命周期（create）、join 注册与 rank 槽租约（纯访问身份，零资源贡献）、block 发号（1GB 默认粒度）；**资源供给端**（host DRAM 段 + 持卡 HBM + MR/EID endpoint）——GVA host/device band 编址归 FAR 端资源，协议与编址保留多 FAR 扩展位（owner_far_id，当前恒 0）。
- **posix_shm 后端改名 simu_adapter**：FAR 化语义 + TCP 数据通道（WSL 功能验证优先路径）。

### 3.2 分层设计与模块划分

**目录层级（定稿）**：

```
jsfs/
├── docs/design_jsfs.md                    # 本设计文档
├── include/
│   └── jsfs.h                             # 唯一对外 C 头：版本/错误码/10 函数/全部类型（无锁 API）
├── python/                                # 训练推理入口（独立 wheel）
│   ├── jsfs_module.cc                     # pybind11 绑定 C ABI（host 轮读写）
│   ├── setup.py                           # pip wheel 打包（JSFS_BUILD 指向静态库）
├── script/                                # 版本生命周期：构建/打包
│   ├── build_and_pack.sh                  # 一键构建 + install 归集 + wheel + .run 打包
│   └── run_pkg_maker/                     # run_header.sh make_run.sh install.sh uninstall.sh pkg_selftest.sh
├── deploy/                                # 运行生命周期：编排/挂载/卸载/状态/自验
│   ├── cluster/bootstrap.sh  cluster/teardown.sh
│   ├── jsfs-mount.sh  jsfs-umount.sh  jsfs-status.sh  deploy_selftest.sh
│   └── systemd/jsfs-daemon@.service  jsfs-store.service  jsfs-poold.service
├── src/
│   ├── common/
│   │   ├── include/                       # gva.h status.h layout_codec.h log.h
│   │   └── src/                           # gva.cc status.cc crc32c.cc log.cc
    │   ├── pool/                              # 数据面内存池抽象（内部适配接口）
    │   │   ├── include/                       # pool_backend.h pool_registry.h
    │   │   ├── mf_adapter/                    # mf_pool_backend + device/（DeviceWheel、eid_conf）
    │   │   ├── simu_adapter/                  # simu_pool_backend（原 posix_shm 改名，FAR 化 + TCP 通道，WSL 默认）
    │   │   └── pool_service/                  # 池服务：pool_server + poold_client（jsfs_poold bin，FAR 端）
│   ├── meta/                              # 池内权威元数据
│   │   ├── include/                       # layout.h meta_access.h dir_tree.h extent_tree.h allocator.h
│   │   └── src/                           # superblock.cc metablock.cc dir_tree.cc extent_tree.cc
│   │                                      # allocator.cc repair_scan.cc
│   ├── control/                           # FS 自定义控制面
│   │   ├── include/                       # frame.h control_store.h cluster.h lock.h
│   │   │                                  # kv_lease.h store_service.h
│   │   ├── src/                           # frame.cc store_client.cc cluster.cc lock.cc
│   │   └── store_service/                 # store_service.cc kv_lease.cc server.cc（jsfs_store bin）
│   ├── daemon/                            # FUSE daemon
│   │   ├── fuse_ops.cc  inode_cache.cc  data_host.cc
│   │   ├── invalidator.cc  daemon_core.cc  main.cc
│   └── client/                            # SDK 实现（对外仅 include/jsfs.h）
│       ├── fs_client.cc  stream_mgr.cc  session.cc
│       └── npu/                           # plan_builder.cc npu_io.cc cabi.cc
├── tools/                                 # mkfs + jsfs_bench + mf_rank_probe（真机双 rank 递交探针）
├── tests/
│   ├── unit/                              # 单测（池语义经 in-process PoolServer）
│   ├── integration/                       # 多进程互操作 + run_mf_pool_it.sh（真机门控）
│   └── support/                           # jsfs_test.h pool_env.h meta_fixture.h
├── examples/                              # 只准 #include <jsfs.h> 或 import jsfs
│   ├── c_example.c  py_training.py
├── CMakeLists.txt                         # JSFS_WITH_MF / JSFS_BUILD_TESTS / JSFS_WITH_PYTHON
└── cmake/                                 # FindLibFuse3.cmake CANN.cmake
```

**依赖方向（单向，CI 校验）**：

```
client ─┬─> meta ──> pool(内部适配接口) ─┬─> mf_adapter ──> DeviceWheel（AIV 设备轮，Jetty star 直达 poold）
daemon ─┤                               ├─────> simu_adapter ──> TCP 通道（WSL 全链路默认）
control ┘                               └─────> pool_service（jsfs_poold：FAR 端，rank 租约 + block 发号 + 资源供给）
                     common（横切，无业务依赖）
```

**CMake targets**：`jsfs_common / jsfs_pool / jsfs_pool_mf / jsfs_pool_simu / jsfs_pool_service(jsfs_poold bin) / jsfs_meta / jsfs_control(jsfs_store bin) / jsfs_daemon(bin) / jsfs_client / jsfs_mkfs / jsfs_bench / mf_rank_probe`；`python/` 为可选目标。WSL 全链路（mkfs/daemon/SDK/测试）默认走 `simu` 后端（记录 backend 字段决定，经 poold 分配）；`JSFS_WITH_MF=ON` 编译 AIV 设备轮（CANN 环境，真机数据面唯一执行形态）。

### 3.3 核心决策记录

| ID | 决策 | 内容与理由 |
| --- | --- | --- |
| D1 | 对外面收敛 | C 单头（`jsfs.h`，10 函数，无锁 API：8 原语 + 用户内存 register/unregister，无 alloc/map，地址翻译不对外）+ Python 薄封装（C 原语 1:1，无组合糖）；host 应用走 FUSE 内核路径，不使用 SDK；SDK 只服务 NPU 进程 |
| D2 | 元数据权威 | 池内 MetaBlock 即权威；无 MDS、无 journal；更新=直接写池内块 |
| D3 | 缓存模式 | 分层验证：本地块逐次 probe；远端块 TTL-first + 可选后台 probe；控制操作永远重验证；strict 模式逐次 probe |
| D4 | 单池 | 固定 pool id；`create(maxDramSize, maxHbmSize)` 双窗；回避底座多池搁置问题 |
| D5 | 元数据格式 | 定长、小端、显式保留字段；所有引用为 GVA；NPU 可直读解析（禁止序列化 C++ 对象内存布局） |
| D6 | 双后端解耦 | `IPoolBackend` 内部适配接口 + `DeviceBatchDesc` 四组数组形状 + simu/mf 双 adapter；simu 为 FAR 化 TCP 通道实现（WSL 全链路验证路径），mf 为 NPU 算子直驱数据面（设备轮唯一形态，无 host memcpy 回退）；空间分配统一经 jsfs_poold 集中执行（block 发号），上层零底座头依赖 |
| D7 | 控制面自研 | store_service（KV+lease）+ cluster（成员/leader）+ lock（fencing，daemon 内部）；正确性链路不经过它们 |
| D8 | 写协议与崩溃一致性 | prepare→submit→commit 两阶段；无 journal：块内 sequence+CRC、superblock A/B、valid bitmap 兼作数据崩溃标记、重挂载修复扫描 |
| D9 | inode 地址策略 | inode_id = MetaBlock GVA；V1 inode GVA 永久 quarantine 不复用；数据块安全等待后可复用 |
| D10 | 池服务化 | 独立池服务进程 jsfs_poold（FAR 端单实例，默认端口 7789）持有池生命周期（POOL_CREATE）、join 注册与 rank 槽租约分配（自动/指定 + lease 保活 + 超时回收，rank=纯访问身份零资源贡献）、block 发号（1GB 默认粒度）；SDK/daemon 作为 NEAR 端经 RPC 申请空间，同节点多进程 rank 冲突由服务端互斥消除 |
| D11 | 发现必填 | `store_url` 为 SDK/daemon/mkfs 唯一发现入口（`pool:<fsid>` 记录 4 段：`data_dir|super_a|backend|poold_addr`）；backend 唯一来源为池记录（mkfs `--backend` 写入，默认 simu）；删除 JSFS_RANK/JSFS_DATA_DIR/JSFS_BACKEND 环境变量回退，`JSFS_DEVICE_ID` 独立语义（进程绑定 NPU 物理卡号，mf 必填） |
| D12 | FAR 资源模型 | 池资源（host DRAM 段 + HBM）集中由 poold（FAR 端）供给：poold 持卡（aclrtMalloc HBM）+ host 段 + MR 注册 + EID endpoint；NEAR 端（SDK/daemon）零资源贡献、不维护池文件，数据面为 star 拓扑（持卡客户端经 Jetty 通道直达 poold）；POSIX 路径数据 = host app → FUSE → daemon（持卡）→ Jetty → FAR；两级分配 = poold 发 1GB block + 客户端 MetaAllocator 本地细分；GVA/协议保留多 FAR 扩展位（owner_far_id，当前恒 0）；原 posix_shm 后端改名 simu_adapter 同走 FAR 化（WSL TCP 通道验证逻辑） |

### 3.4 多节点多卡部署模型

| 部署项 | 基线 | 说明 |
| --- | --- | --- |
| FUSE daemon | 每访问节点 1 个（每挂载点 1 实例） | 控制面常驻；NEAR 端 join 拿访问 rank；mf 场景持卡（Jetty 通道递交 FAR），simu 场景不持卡 |
| 训练/推理进程 | 每进程 `jsfs_init` 加入同一单池 | NEAR 端访问者（零资源贡献）；rank 经 jsfs_poold join 自动分配；递交经持卡 Jetty 通道直达 FAR |
| store_service | 独立进程 jsfs_store（默认端口 7788，生产建议 3 实例冷备） | 自研 KV+lease；bootstrap 发现/成员/锁/失效底座 |
| jsfs_poold | 独立进程（FAR 端单实例，默认端口 7789） | 池生命周期、rank 槽租约、block 发号、**资源供给**（host DRAM 段 + 持卡 HBM + MR/EID endpoint） |
| FAR 节点 | poold 所在节点（资源集中供给） | 池 host/device band 落此；后续多 FAR 扩展经 owner_far_id |
| 挂载顺序 | bootstrap.sh：jsfs_store → jsfs_poold（POOL_CREATE + FAR 资源就绪）→ mkfs（格式化 + 注册 `pool:<fsid>` 记录 4 段）→ 各 daemon join（经 poold 取 rank）→ mount | 三件套（store/poold/daemon）；池首建单并发 |

### 3.5 控制面与数据面交互矩阵

| 操作 | Host CPU 控制面 | NPU 数据面 | 稳态是否触碰元数据 |
| --- | --- | --- | --- |
| lookup/getattr/readdir | daemon 缓存 probe / 未命中读池内目录页 | 无 | probe 必发生；整页读取仅未命中 |
| create/unlink/rename | daemon 直接改池内块（extent 表/目录页/分配器）+ 失效 hint | 无 | 是 |
| jsfs_open | 解析+校验+plan 编译+段表就绪+会话登记 | 计划预置 | 是（仅一次） |
| jsfs_submit（读） | 无 | 设备批量直读远端 GVA | 否（probe 由 refresh/周期兜底） |
| jsfs_prepare_write | 分配 extent、写 extent 表、layout_version++ | 无 | 是 |
| jsfs_submit（写段） | 无 | 直写已授权段 | 否 |
| jsfs_commit | valid 合并、size/mtime 更新、发布 | 同步相关 stream | 是 |
| FUSE read/write | bounce 缓冲 + copy 引擎；同步更新元数据 | 无 | 是（每 write 一次） |
| fsync/close | 同步 stream + 最终 commit / 未提交 prepare 处理 | 完成事件 | 是 |

### 3.6 核心流程（主链路）

```mermaid
sequenceDiagram
    autonumber
    participant T as 训练进程（SDK）
    participant M as 元数据池（MetaBlock/目录页）
    participant P as 数据池（数据块 GVA）

    Note over T: jsfs_init：加入单池（NEAR）
    T->>M: jsfs_open(path)：逐级 probe 目录页 → inode_gva
    T->>M: 校验 MetaBlock 头（magic/self_gva/fsid/gen/CRC）+ 权限
    T->>M: 读 extent 表（layout_version 快照）
    T->>T: plan 编译 → 平坦段表就绪 → 会话登记
    Note over T: 稳态读：submit = 纯数据面
    T->>P: jsfs_submit（读批次）
    Note over T: 追加写：两阶段
    T->>M: jsfs_prepare_write：分配 extent + extent 表 + layout_version++
    T->>P: jsfs_submit（写段，仅授权范围）
    T->>T: stream 同步
    T->>M: jsfs_commit：valid 合并 + size/mtime → 发布（其他节点可见）
```

---

## 4. 详细设计

### 4.1 核心数据结构

> 全部小端、定长、显式保留字段；字段偏移为设计基线，实现阶段经 codec 模型对照测试后冻结；禁止直接序列化 C++ 对象内存布局。

#### 4.1.1 Superblock（A/B 双记录，各 4KiB）

位置：专用 slice 偏移 0（A）与 0x1000（B），交替提交，读取时取校验通过且 sequence 较大者；slice GVA 经 bootstrap 定位符（store_service：fsid→superblock GVA）发布，挂载方凭定位符获取。

| 字段 | 类型 | 说明 |
| --- | --- | --- |
| magic / format_version | u32 / u32 | 识别与格式代次；不兼容拒绝挂载 |
| fsid | u64×2 | 文件系统实例标识 |
| cluster_uuid | u64×2 | 部署集群标识，防误挂 |
| sequence | u64 | 提交序号（A/B 单调） |
| root_inode_gva / root_gen | u64 / u64 | 根目录 inode 位置与代次（root 的 FUSE nodeid 特判为 1） |
| chunk_size / slab_default | u32 / u32 | 数据逻辑块与预取 slab 大小 |
| max_dram_size / max_hbm_size | u64 / u64 | 单池双窗槽大小（建池参数快照，join 校验一致） |
| data_op_type | u32 | 池数据面 op 位（如 DEVICE_SCHEDULE\|DEVICE_RDMA） |
| world_size | u32 | 建池参与进程数快照（statfs 容量计算） |
| features / ro_compat | u64 / u64 | 可选特性与只读兼容位 |
| crc32c | u32 | 整记录校验 |

#### 4.1.2 MetaBlock（4KiB，64B 对齐）

**头部（0x000–0x09F，header_crc32c 覆盖）**：

| 偏移 | 大小 | 字段 | 说明 |
| --- | --- | --- | --- |
| 0x000 | 4/4 | magic / format_version | 0x4A534653（'JSFS'） |
| 0x008 | 4/4 | record_type / flags | DIR / FILE / SYMLINK |
| 0x010 | 8 | self_gva | == inode_id == FUSE nodeid（0/1 保留） |
| 0x018 | 8 | fsid | |
| 0x020 | 8 | generation | probe 要素①；V1 inode 不复用，实际不变 |
| 0x028 | 8 | sequence | probe 要素②（更新即递增） |
| 0x030 | 4/4 | mode / uid | |
| 0x038 | 4/4 | gid / nlink | |
| 0x040 | 8 | size | commit 发布点 |
| 0x048 | 8×3 | atime / mtime / ctime | ns；noatime 下 atime 仅创建时写 |
| 0x060 | 8 | parent_gva | rename 环路检查 |
| 0x068 | 8 | version_field | probe 要素③：DIR=dir_version / FILE=layout_version |
| 0x070 | 8 | payload_gva | DIR: 目录页树根 / FILE: extent 树根 / SYMLINK: 目标块 |
| 0x078 | 4 | inline_count | 内联项数 |
| 0x07C | 4 | session_refs | 活跃 SDK 会话计数（open++/close--） |
| 0x080 | 8 | writer_hint | 最近写会话摘要（诊断，非权威） |
| 0x090 | 4 | header_crc32c | 覆盖 0x000–0x08F |

**内联载荷区（0x0A0–0xFDF，payload_crc32c 于 0xFE0）**：按 record_type 二选一：

- FILE：`ExtentRecord[61]`（64B/项，覆盖 ≤122MiB；大文件走 payload_gva 指向的 extent 页链，255 条/页）
- DIR：小目录内联 `DirEntry[40]`（96B/项，name≤67B 内联；长名溢出页为 M3 项）
- SYMLINK：目标路径（≤3872B）

**probe 三要素 = {generation, sequence, version_field}**，位于头部前 0x70 字节内，远端 probe 为一次 ≤128B 拷贝。

#### 4.1.3 ExtentRecord（64B）

| 偏移 | 字段 | 说明 |
| --- | --- | --- |
| 0x00 | u64 logical_start | 起始 chunk 号（chunk=2MiB） |
| 0x08 | u32 chunk_count / u32 state | 连续块数；FREE/ALLOCATED/COMMITTED/DELETING |
| 0x10 | u64 data_gva | 数据块起始 GVA（2MiB 对齐） |
| 0x18 | u32 owner_rank / u32 valid_kind | 0=未写 1=valid_range 2=valid_bitmap |
| 0x20 | u64 physical_length | 已分配物理长度 |
| 0x28 | u64 block_generation | 数据块代次（GC/quarantine 用；NPU 计划携带但不用于底座鉴权） |
| 0x30 | u64 valid_off / u64 valid_len | kind=1 有效区间；kind=2 时 0x30 存 valid_bitmap_gva |

ExtentRecord 共 64B（0x00–0x3F 纯字段），无每记录 CRC——记录完整性由所在 MetaBlock/页的 payload CRC 覆盖；extent 页每页 255 条。

**有效数据语义**：新分配块未写区域逻辑读零；顺序追加用 valid_length；随机写非连续有效区用 4KiB 粒度 valid bitmap。位图属元数据，open/prepare 阶段转换为 plan 中的"数据段+零段"，NPU 每次读取不再加载位图。

#### 4.1.4 目录页（16KiB）

| 部分 | 内容 |
| --- | --- |
| 页头（64B） | page_gva、owner_gva、generation、version、count（u32）、first_free（u32）、next/prev_gva、crc32c（页头+槽区整体校验） |
| 槽区 | 169 槽 × 96B 开放寻址（线性探测）：name_hash u64（仅加速定位）、child_gva、child_gen、name_len u16、type u8、state u8（空/占用/墓碑）、name[68] |
| 页链 | 目录页按链组织（M2：叶链顺序扫描 + 页内开放寻址；B+Tree 内部索引为 M3 优化项）；readdir 沿链顺序扫描 |

名称限制：单名 ≤67B（M2 实现值；长名溢出页支持 ≤255B 为 M3 项），路径 ≤4096B，拒绝 NUL 与 '/'；`. ` 与 `..` 不作为普通叶项保存。readdir cookie = {dir_version, 页序号, 槽位}；目录版本变化返回 EAGAIN。

#### 4.1.5 slice 所有权子分配器与 quarantine

- **slice 所有权**：每个 `IPoolBackend::Allocate` 返回的 slice（2MiB 对齐大段）归发起进程独占；进程对自有 slice 内子分配（4KiB 元数据槽 / 16KiB 页 / 2MiB 数据块）零跨节点同步。
- 分配策略：本地 slice 优先（本地 CPU 直解引用快路径）；容量不足再 `Allocate(Media, size)` 向池申请新 slice（NEAR 本地或 master 选点远端，底座保证并发安全）。
- **quarantine**：释放的数据块进入隔离期（≥ 最长缓存 TTL + FUSE 超时 + 会话退出等待 + 失效 hint 确认窗），到期回 freelist；inode GVA V1 永久不复用（元数据空间换 ABA 安全）。
- 空闲结构：进程内红黑树区间树 + 位图（槽级）；slice registry 记录 {gva 区间, owner, 用途}（进程私有，非池内共享状态）。

#### 4.1.6 会话登记（无 journal 的活跃会话）

- `jsfs_open` 在 MetaBlock 上 `session_refs++`，`jsfs_close` 递减；`writer_hint` 记录最近写会话摘要（仅诊断）。
- 用途：unlink/删除路径据此延迟物理回收；quarantine 时长覆盖 `session_refs` 清零等待。
- 应用单写契约下该计数为无竞争更新；恢复场景（进程崩溃）由会话 TTL（会话续租派生，默认 30s）兜底递减。

### 4.2 接口设计

#### 4.2.1 对外 C API（include/jsfs.h，唯一公开面，10 函数）

```c
#define JSFS_ABI_VERSION 1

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
    void    *stream;
    char     store_url[256];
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
    const jsfs_io_seg_t *segs;
    uint32_t count;
    uint32_t addr_type;
    uint32_t flags;
} jsfs_io_batch_t;

int32_t jsfs_init(const jsfs_config_t *cfg);
void    jsfs_uninit(void);
int32_t jsfs_open(const char *path, uint32_t flags,
                  const jsfs_open_options_t *opt, jsfs_file_t **out);
int32_t jsfs_close(jsfs_file_t *file, uint32_t flags);
int32_t jsfs_submit(jsfs_file_t *file, const jsfs_io_batch_t *batch, void *stream);
int32_t jsfs_prepare_write(jsfs_file_t *file, uint64_t offset, uint64_t length);
int32_t jsfs_commit(jsfs_file_t *file, uint32_t flags);
int32_t jsfs_refresh(jsfs_file_t *file, uint64_t expected_layout);
int32_t jsfs_register_buffer(void *ptr, uint64_t size, uint32_t addr_type);
int32_t jsfs_unregister_buffer(void *ptr);
```

`stream` 一律为 `void*`，公开头零 CANN 依赖。`jsfs_ino_t` 即 MetaBlock GVA，同时是 FUSE nodeid（0/1 保留）。

**用户内存模型**：递交段的本端地址（`local_addr`）由 `jsfs_io_batch_t.addr_type` 批级解释——`JSFS_ADDR_GVA`（0，零值兼容：池编址，SDK/引擎内部翻译）或用户经 `jsfs_register_buffer` 注册的内存实际指针（`JSFS_ADDR_HOST`：进程 DRAM；`JSFS_ADDR_DEVICE`：NPU HBM）。递交时用户直接填注册内存的指针数值（不签发代理 GVA，对齐底座 memfabric 注册语义：登记后 IO 传原始地址）。段的远端端点（文件数据 extent）恒为 GVA，由 SDK 编译期生成，用户无感。用户内存仅作本端源（写）/目的（读）。

**结构字段说明**：

| 结构 | 字段 | 说明 |
| --- | --- | --- |
| jsfs_config_t | struct_size / abi_version | 结构大小与 ABI 版本；不匹配拒绝初始化 |
| jsfs_config_t | device_id | NPU 设备号 |
| jsfs_config_t | flags | JSFS_OPEN_READ / JSFS_OPEN_WRITE / JSFS_OPEN_STRICT |
| jsfs_config_t | prefetch_bytes | 布局计划预取窗口；0 表示全量 |
| jsfs_config_t | stream | 默认 stream（底座 stream 语义） |
| jsfs_config_t | store_url | 控制面 bootstrap 地址；必填（空串 EINVAL） |
| jsfs_config_t | fsid | 文件系统实例标识 |
| jsfs_open_options_t | struct_size / abi_version / flags | 会话级选项，预留扩展 |
| jsfs_io_seg_t | file_offset / local_addr / size | 文件逻辑偏移、本端缓冲地址（按批级 addr_type 解释）、本段字节数 |
| jsfs_io_seg_t | is_write | 0 读 / 1 写；写段必须落在已 prepare 窗口 |
| jsfs_io_seg_t | flags | 段级属性（预留） |
| jsfs_io_batch_t | segs / count / addr_type / flags | 段数组、段数、本端地址类型（批级，整批同类）、批量属性（预留） |

**函数语义**：

| 函数 | 语义 |
| --- | --- |
| jsfs_init / jsfs_uninit | 进程加入单池（NEAR）／退出 |
| jsfs_open | 解析→校验→plan 编译→段表就绪→会话登记 |
| jsfs_close | 会话终止；处理未提交 prepare |
| jsfs_submit | 稳态数据面批量提交；读任意段，写段须已 prepare；返回 0 仅表示入队成功 |
| jsfs_prepare_write | 写阶段①：分配 extent、写 extent 表、layout_version++ |
| jsfs_commit | 写阶段②：valid 合并、size/mtime 发布；返回 0 才表示本写事务完成 |
| jsfs_refresh | 布局失效后废弃旧计划并重新编译 |
| jsfs_register_buffer | 注册用户内存（addr_type 显式声明 HOST/DEVICE）：mf 后端做 MR/映射注册使递交路径可达；simu 后端仅登记校验。递交时填该指针本身 |
| jsfs_unregister_buffer | 注销注册（引用归零后递交拒绝） |

分布式锁不对外暴露：目录/文件的创建删除等元数据互斥由 jsfs_daemon 内部经控制面完成（见 §4.3.4），SDK 数据面保持零控制面。

**错误码**（与 `common/status.h` 对齐）：

| 码 | 场景 | 处理规则 |
| --- | --- | --- |
| JSFS_ESTALE | generation/layout_version/sequence 过期 | 停止旧 I/O → refresh/重新 open；禁止重用旧计划地址 |
| JSFS_EPERM_WRITE | 写段未 prepare 或越权 | 先 prepare_write；不是错误重试 |
| JSFS_ENOSPC | slice/池无法扩展，或 inode quarantine 超限 | 扩容/GC；不覆盖旧块 |
| JSFS_EIO | 池读写失败/CRC 错误 | 保留现场；不盲目重试 |
| JSFS_ETIMEDOUT | stream/池/控制面超时 | 查询完成状态后以同参数重试 |
| JSFS_EAGAIN | 目录版本变化/readdir cookie 失效 | 重读目录页新 cookie |
| JSFS_ENOENT | 目录项不存在 | 调用方按未命中处理 |
| JSFS_EEXISTS | create 目标已存在 | 返回调用方；不重试 |
| JSFS_ENODEV | NPU/驱动/池 op 不支持 | 部署预检；不自动静默回退 |
| JSFS_EBUSY | 会话冲突 | 退避后重试 |
| JSFS_ENOSYS | 预留 | 调用方降级处理 |

#### 4.2.2 Python API（python/jsfs，C ABI 原语的 1:1 薄封装，无组合糖）

```python
import jsfs
import numpy as np

jsfs.init(fsid=0x1234ABCD, store_url="127.0.0.1:7788")
buf = np.empty(size, dtype=np.uint8)
jsfs.register_buffer(buf, jsfs.ADDR_HOST)

f = jsfs.open("/data.bin", jsfs.OPEN_READ | jsfs.OPEN_WRITE)
jsfs.prepare_write(f, offset, length)
jsfs.submit(f, [(offset, buf, 0, length, 1)], jsfs.ADDR_HOST)
jsfs.commit(f)
data_seg = jsfs.submit(f, [(offset, buf, 0, length, 0)], jsfs.ADDR_HOST)
jsfs.close(f)
jsfs.unregister_buffer(buf)
jsfs.uninit()
```

绑定层（`python/jsfs_module.cc`，pybind11）只做参数转换与错误码→RuntimeError 映射：模块级函数镜像 C 原语；`register_buffer` 消费 Python buffer 协议（numpy/bytes/bytearray，取 `ptr/size` 转发）；`submit` 段为 `(file_offset, buffer, 缓冲内偏移, size, is_write)` 元组列表，转换时以 `buf.ptr + 偏移` 填段表——递交路径零数据拷贝；`open` 返回轻量 opaque 句柄。GIL 在递交期间释放。wheel 经 `python/setup.py` 打包（`JSFS_BUILD` 指向构建库，`pip wheel` 产出，仅依赖 `libjsfs_client` 与 `jsfs.h`）。类文件易用接口（read/write 糖）为后续迭代项，不进 v1。

#### 4.2.3 模块内部适配接口（src/*/include，仓库内可见，不安装）

**`pool/include/pool_backend.h`**：

```cpp
enum class Media { HOST, DEVICE };
enum class AddrType : uint32_t { kGva = 0, kHost = 1, kDevice = 2 };
struct GvaInfo   { Gva gva; uint32_t owner_rank; uint64_t size; };
struct LocalView { void* ptr; uint32_t rank; };
struct DeviceBatchDesc {
    const uint64_t *sources;
    const uint64_t *destinations;
    const uint64_t *data_sizes;
    uint32_t        batch_size;
    uint32_t        src_type;
    uint32_t        dst_type;
};
struct HostBatchDesc {
    const uint64_t *src;
    const uint64_t *dst;
    const uint64_t *sizes;
    uint32_t        count;
    uint32_t        flags;
};
class IPoolBackend {
public:
    virtual ~IPoolBackend() = default;
    virtual Status Join(const PoolConfig&) = 0;
    virtual Status Allocate(uint64_t size_2m_aligned, Media, GvaInfo* out) = 0;
    virtual Status GvaToLocalPtr(Gva, LocalView* out) = 0;
    virtual Status Copy(Gva src, Gva dst, uint64_t size, uint32_t flags) = 0;
    virtual Status BatchCopy(const HostBatchDesc&) = 0;
    virtual Status DeviceBatchCopy(const DeviceBatchDesc&, void* stream) = 0;
    virtual Status RegisterBuffer(void* ptr, uint64_t size, AddrType type) = 0;
    virtual Status UnregisterBuffer(void* ptr) = 0;
    virtual Status Wait() = 0;
    virtual Status Shutdown() = 0;
};
```

`DeviceBatchDesc` 为四组数组整体递交 + **批级地址类型**（`src_type`/`dst_type`，整批同类；`kGva`=池编址由后端翻译，`kHost`/`kDevice`=用户注册内存的实际指针直接使用）；传输方向由后端按段地址自动判定，读写段允许混合，单批超限由引擎分轮递交。`RegisterBuffer/UnregisterBuffer` 对应用户内存注册：mf 后端做 MR/映射注册，simu 后端仅登记校验。`HostBatchDesc` 维持 GVA-only（host 批量路径不做类型扩展）。

**地址翻译分层**（递交段表统一形态：地址数值 + 批级类型，两种翻译位置消费同一形态，接口零差异）：

- v1（当前实现）：翻译在后端 host 段编译期——GVA 经算术即定位（Decode/ResolvePtr，零查表），用户指针段跳过翻译直接使用；
- v2（真机迭代）：翻译移入 AIV kernel——GVA→实际地址映射表常驻 GM（HBM 元窗口），kernel 内 SIMT 并行翻译后提交 WQE/memcpy，host 递交热路径缩至数组指针与两个类型标量；切换封闭于 mf_adapter/DeviceWheel 内部，接口、段表递交形态、SDK 与用例零改动。

**`pool/include/pool_registry.h`**：`CreatePoolBackend(std::string_view name)`，按池记录 backend 字段创建 adapter（"simu" / "mf"）。

**adapter 映射（FAR 模型，star 拓扑：客户端零资源贡献，递交对端恒 poold）**：

| 接口 | simu_adapter（原 posix_shm 改名，WSL 全链路默认） | mf_adapter（真机数据面，设备轮唯一形态） |
| --- | --- | --- |
| Join | poold join 拿 rank + link（TCP 通道会话建立）；零本地资源 | 查 rootinfo（`/etc/hccl_rootinfo.json`，按 JSFS_DEVICE_ID 取本进程 EID）→ link poold 上报链路身份、收 poold endpoint → DeviceWheel 建通道（对端=poold FAR 资源） |
| Allocate | 转发 poold Alloc（block 发号，1GB 默认）+ MetaAllocator 本地细分 | 同左（simu/mf 分配语义同构） |
| GvaToLocalPtr | 通道读（数据在 FAR 端，无本地映射） | DeviceWheel 通道递交（无本地映射；调试/元数据路径经通道原语） |
| Copy / BatchCopy | TCP 通道搬运 | Jetty 通道递交 |
| DeviceBatchCopy | 循环 TCP 搬运模拟（语义同构） | 批量段表引擎 → DeviceWheel 递交（见下） |
| Wait / Shutdown | 通道会话清理 | 通道 drain / 资源清理 |

**批量段表引擎**（`DeviceBatchCopy`，四组数组一次递交，借鉴 dsa_rmt 递交机制）：

- **段级校验前置**：递交时一次校验全部段的 GVA 范围/尺寸；错误段整批拒绝（零移动），记录错误码与段号；
- **分轮发布**：按固定轮大小（1024 段/轮）分轮执行，批量段数无上界；
- **界护**：在途段数上限（4096）准入门控，超限返回 EAGAIN，`Wait` drain 后放行；
- **状态页**：递交完成事件（段完成/失败计数、轮次、错误段定位、时间戳），submit 与完成解耦，SDK 轮询查询；
- **指纹短路**：段表指纹（源/目的/尺寸哈希 + 批级 src/dst 类型）+ 池代次绑定（Allocate 递增代次使指纹失效），重复递交跳过校验与映射重建；
- **执行器**：DeviceWheel（AIV kernel 单边递交）为唯一执行形态；simu 后端以循环 TCP 搬运模拟，语义与完成协议同构，测试用例集同构。

**后端部署形态**：

- simu（WSL 全链路默认）：poold（FAR 端）持资源段（mmap）；客户端 Join=link（TCP 通道会话）；mkfs（经 poold POOL_CREATE + 临时 rank Join 格式化）、daemon（每挂载点一个）、SDK（每进程一个）各自 poold Join 得 rank 后 backend Join；数据递交经 TCP 通道承载。发现链唯一：`store_url` → `pool:<fsid>` 记录（`data_dir|super_a|backend|poold_addr` 4 段）→ poold POOL_JOIN（得 rank/world/容量）→ backend Join。
- mf（真机，`JSFS_WITH_MF=ON` 编译）：客户端持卡（`JSFS_DEVICE_ID` 必填）；EID 唯一来源 `/etc/hccl_rootinfo.json` 按 device_id 匹配条目（`JSFS_EID_CONF` 可覆盖路径，`FindEidByDevice`）；Join 时 POOL_LINK 上报 (rank, device_id, eid) 并接收 FAR 注册描述符（poold 侧 host 段经 halHostRegister → DVA → HcommMemReg → HcommMemExport 导出）→ 建 Jetty 通道（对端=poold）；poold 持卡（`CreateFarDevice`：dlsym libascendcl/libhcomm/libascend_hal）供给 HBM + host DRAM 段（B→A 串联注册链）。客户端不建池文件、不预留本地数据段。
- 通道拓扑：每客户端单 endpoint（本地 EID，UB_CTP）+ 单 multi-channel 实体（`asc::make_multi_channel_handle`，对端=poold endpoint 的 FAR 资源 MR）；kernel 接收实体 device 地址，从 owned 句柄区（实体布局 {24B 头 + remote_info×N + ChannelHandle×N}）原位 GM 读句柄按 channel_idx 路由；host 不回读句柄、不对组内通道做独立操作，销毁统一走 `destroy_multi_channel_handle`。
- 递交模型：单次 kernel launch 处理整轮段表（段表 32B/段：{dst, src, len, dir, channel_idx}，host 排序）；kernel 内 SIMT 批句柄绑定通道、相内 1024-lane 并行构造 WQE、队列满 batch_commit+drain+重试、per-core 64B 状态槽 {phase, done, first_failed}；用户 host 内存段经 MR 注册由 kernel DMA 直读；提交后 host 侧完成事件轮询。
- 运行时配置项（环境变量，mf 后端）：`JSFS_DEVICE_ID`（进程绑定 NPU 物理卡号，必填，进程作用域）、`JSFS_MF_FATBIN`（fatbin 路径，必填）、`JSFS_RT_LIB`/`JSFS_HCOMM_LIB`（默认 libascendcl.so / libhcomm.so，仅非标部署覆盖）、`JSFS_EID_CONF`（rootinfo 路径覆盖，默认 /etc/hccl_rootinfo.json）、`JSFS_MF_BLOCKDIM`（默认 8）、`JSFS_MF_LINK_TIMEOUT_MS`（默认 60000）。
- 编译矩阵：设备轮 host 代码默认零 CANN 头依赖（全 dlsym，含无 asccomm 头时的通道 dlsym 回退路径），无卡环境 Join 即返回 ENODEV；`JSFS_WITH_MF=ON` 且存在 `ASCEND_HOME_PATH` + asccomm 头时：`JSFS_MF_CANN=1` 激活实体路径（include asccomm/asccomm_host.h，链接 libascendcl）并经 ascendc_fatbin_library 编译 kernel。

**`control/include/control_store.h` / `control/include/cluster.h` / `control/include/lock.h`**：

```cpp
class IControlStore {
public:
    virtual Status Get(const std::string& key, std::string* val) = 0;
    virtual Status Set(const std::string& key, const std::string& val) = 0;
    virtual Status Cas(const std::string& key, const std::string& expect,
                       const std::string& val) = 0;
    virtual Status Lease(const std::string& key, uint32_t ttl_ms, uint64_t* token) = 0;
    virtual Status Renew(const std::string& key, uint64_t token, uint32_t ttl_ms) = 0;
    virtual Status Watch(const std::string& prefix, WatchCb cb) = 0;
};

class ClusterManager {
public:
    explicit ClusterManager(StoreClient* store);
    Status Join(const std::string& fsid, uint32_t rank, const std::string& endpoint,
                uint32_t ttl_ms);
    Status Leave();
    Status Members(const std::string& fsid, std::vector<MemberInfo>* out);
    Status ElectLeader(const std::string& fsid, const std::string& scope, uint32_t ttl_ms,
                       LeaderCb cb);
    void StopLeader();
    bool IsLeader() const;
};

class LockService {
public:
    explicit LockService(StoreClient* store);
    Status Acquire(uint64_t fsid, uint64_t ino, LockMode mode, uint32_t ttl_ms,
                   std::unique_ptr<LockHandle>* out);
    Status Release(std::unique_ptr<LockHandle> handle);
};
```

**控制面键规范**（store_service 全局键空间）：

| 键 | 值 | 用途 |
| --- | --- | --- |
| `pool:<fsid>` | `data_dir|super_a|backend|poold_addr`（`\|` 分隔，super_a 为十六进制 GVA，poold_addr 为 `host:port`） | mkfs 注册；SDK store_url bootstrap 与 daemon `--store` bootstrap 的唯一发现入口（backend 与 poold 地址均取自记录） |
| `inval:<fsid>:<ino>` | layout epoch | SDK commit / daemon 写完成发布（daemon 侧去抖合并），订阅 daemon notify 失效内核缓存 |
| `member:<fsid>:<rank>` | endpoint | cluster 成员（LEASE，心跳续租） |
| `leader:<fsid>:<scope>` | 空 | leader 竞选（LEASE） |
| `lock:<fsid>:<ino>` | 空 | daemon 元数据写锁（LEASE，token 即 fencing） |

store_service 为独立进程单实例（bin `jsfs_store`，默认端口 7788，`--host`/`--port` 可配）；`deploy/cluster/bootstrap.sh` 拉起 store 与 poold 并可选执行 mkfs 注册池记录。多文件系统 = 多条 `pool:<fsid>` 记录，各自独立 daemon 组与键前缀，互不干扰；daemon 之间不互联，store 为唯一协调点（bootstrap/锁/失效/成员）。

**`pool/pool_service/`（池服务，bin `jsfs_poold`，默认端口 7789）**：

```cpp
class PoolServer {  Status Start(host, port); ... };        // 池生命周期 + 会话表 + 100ms sweep
class PooldClient {                                        // NEAR 端客户端（rank 租约持有者）
    Status Create(fsid, world, max_dram, max_hbm);         // POOL_CREATE（幂等，已存在返回 Eexists）
    Status Join(fsid, requested_rank, ttl_ms);             // POOL_JOIN（0xFFFFFFFF 自动选槽；返回 rank/world/dram/hbm）
    Status Leave();                                        // POOL_LEAVE
    Status Alloc(media, size_2m_aligned, GvaInfo* out);    // POOL_ALLOC（集中分配，GVA 公式编址）
    uint32_t rank(); uint32_t world(); uint64_t max_dram(); uint64_t max_hbm();
};
```

- 协议：复用 control 帧格式，opcode `kOpPoolCreate=0x0201 / kOpPoolJoin=0x0202 / kOpPoolRenew=0x0203 / kOpPoolLeave=0x0204 / kOpPoolAlloc=0x0205 / kOpPoolInfo=0x0206`；响应携带小端 TLV 字段。
- rank 槽租约：join 占槽（rank_owner 互斥，冲突 Ebusy）、后台 renew 线程 ttl/3 续租、超时 sweep 回收（100ms 周期）后 rank 可再分配。
- GVA 编址：host 带 `0x280000000000 + rank*max_dram + used`，device 带 `0x100000000000 + rank*max_hbm + used`；max_dram/max_hbm 即每 rank 槽容量。
- 集中分配：`Alloc` 校验 size 2M 对齐与槽容量（超容量 Enospc、参数非法 Einval、会话过期 Estale），分配记账在服务端，双后端（simu/mf）均经 `PoolConfig.poold` 注入客户端后转发。
- `PoolConfig` 增加 `PooldClient* poold` 字段；backend `Join` 不再本地 bump。

**接口语义**：

| 接口 | 语义 |
| --- | --- |
| IControlStore | 控制面底座 KV：Get/Set/CAS/Lease（TTL 签发，可选 value 随租约存储）/Renew（续租）/Watch（前缀订阅，写操作异步推送 EVENT 帧）；由自研 store_service 实现（TCP + 自研二进制帧：16B 头 {magic, total_len, request_id, opcode, flags} + 小端 TLV payload） |
| ClusterManager | 成员与 leader：Join 注册（LEASE + 心跳续租 ttl/3）；Members 经 Scan 前缀枚举（TTL 过期即淘汰）；ElectLeader 经 LEASE 竞选 + 后台续租（ttl/2），失主回调 LeaderCb(false) 后重新竞选。全部经 IControlStore 实现，无自有存储 |
| LockService | 元数据写锁（仅 EX）：键 `lock:<fsid>:<ino>`，LEASE 签发 token；Acquire 返回含全局单调 fencing token 的句柄（后台续租线程 ttl/3）；持有者崩溃由 lease 过期自动释放。调用方为 jsfs_daemon 的元数据写路径，不对外暴露 |

**`meta/include/meta_access.h` / `dir_tree.h` / `extent_tree.h` / `allocator.h`**（daemon 与 client 共用）：

```cpp
struct BlockHead { uint64_t generation; uint64_t sequence; uint64_t version_field; };

Status ReadMeta(Gva ino, MetaBuf* out, const ReadOpt& opt);
Status ProbeHead(Gva ino, BlockHead* out);
Status WriteMeta(Gva ino, const MetaMut& mut);

Status Lookup(Gva dir, std::string_view name, DirEntry* out);
Status Insert(Gva dir, const DirEntry& entry);
Status Remove(Gva dir, std::string_view name);
Status ReadDir(Gva dir, Cookie in, DirPage* out, Cookie* next);

Status LoadPlan(Gva file, ExtentPlan* out);
Status AddExtent(Gva file, const ExtentRecord& record);
Status CommitValid(Gva file, const ValidUpdate& update);
Status Truncate(Gva file, uint64_t new_size);

Status AllocMeta(BlockRef* out);
Status AllocData(uint64_t chunks, DataRef* out);
Status FreeDataQuarantine(const DataRef& ref);
Status SliceReserve(uint64_t bytes);
```

**接口语义**：

| 头文件 | 语义 |
| --- | --- |
| meta_access.h | probe 与块读写原语：ReadMeta 本地直读或远端 4KiB 拷贝；ProbeHead 本地解引用或远端 ≤128B 拷贝；WriteMeta 整块重写 + sequence 递增 + CRC 重算（单写契约下无锁） |
| dir_tree.h | Lookup O(logN) 页读并完整比较名称；Insert/Remove 目录项；ReadDir 沿叶链分页 |
| extent_tree.h | LoadPlan 将内联+树压平为按 chunk 排序的平数组；AddExtent 服务 prepare；CommitValid 服务 commit；Truncate 旧块 DELETING 后进 quarantine |
| allocator.h | 进程内 slice 所有权分配：4KiB 元数据槽 / 2MiB 数据块 / quarantine 释放 / 高水位 slice 预取 |

**client（SDK 内部分层）**：`cabi.cc`（jsfs.h 实现入口）→ `fs_client.cc`（会话与写事务）→ `npu/plan_builder.cc`（extent plan 编译为平坦段表，四组数组就绪形态，含零段标注）→ `npu/npu_io.cc`（批量递交：段裁剪/映射/组装四组数组，分批递交与段完成统计）→ `stream_mgr.cc`（stream 与事件生命周期）。

#### 4.2.4 三层可见性规则（CI 硬规则）

| 层 | 位置 | 可见者 |
| --- | --- | --- |
| 公开 API | `include/jsfs.h` | 外部用户、examples、python 绑定——只有 client 语义 |
| 内部适配接口 | `src/*/include/` | 仓库内模块（adapter 实现者、跨模块调用），不安装 |
| 私有实现 | `src/**` 其余 | 单模块内部 |

- 用户视角只有 client 一层：锁不对外暴露，用户感知不到 control 模块（元数据互斥由 daemon 内部完成）；`IPoolBackend`/`IControlStore` 等均为内部适配接口。
- 安装与分发（as-built）：`cmake --install` 在默认前缀（/usr/local）时重定向到源内 `output/`，归集 `include/jsfs.h`（唯一公开头）、`lib64/libjsfs_client.so`（SHARED，另保留静态库供内部链接）、`bin/{jsfs_daemon,jsfs_store,jsfs_poold,jsfs_mkfs,jsfs_bench}`、`deploy/`（mount/umount/status/bootstrap/teardown/deploy_selftest + systemd 三单元）；`script/build_and_pack.sh` 一键构建 + 归集 + wheel + 打自解压 `.run` 包（`script/run_pkg_maker/`：tar payload + shell header，`pkg_selftest.sh` 打包自测），安装至 `/usr/local/jsfs/<version>` + `latest` 符号链接 + `set_env.sh`，支持 `--install-path/--uninstall/--skip-wheel`；examples/tests 只允许 include 公开头。

### 4.3 关键算法 / 逻辑

#### 4.3.1 分层验证缓存（daemon）

缓存一致性按"块是否本地"分层，避免远端块每次访问付出一个 RTT：

| 层 | 验证策略 | 前台成本 | 一致性 |
| --- | --- | --- | --- |
| 本地块（进程自有 slice） | 每次使用前 probe（本地解引用 + 三要素比较） | 百 ns 量级 | 强一致 |
| 远端块·普通查询 | TTL-first：TTL 内命中直接使用（零 RTT）；TTL 过期先 probe 头（≤128B），三要素未变则续期继续使用，变化才整块/整页重载 | 过期时摊销 1~2 次远端拷贝 | 有界陈旧，≤TTL |
| 远端块·后台 probe（可选） | 后台线程按周期（默认 TTL/2，可配）刷新热条目头 | 前台零 RTT | 陈旧窗口收窄至后台周期 |
| strict 模式（应用显式开启） | 每次访问 probe，逐次验证 | 全额 | 强一致 |

- **probe 三要素** = {generation, sequence, version_field}；本地 probe 为一次解引用，远端 probe 为一次 ≤128B 拷贝。
- **硬规则**：控制操作（open/prepare/commit/unlink/rename）永远重验证；FUSE 内核超时 ≤ daemon 剩余 TTL（entry_timeout/attr_timeout 下发时取 min），避免内核缓存活得比 daemon 缓存久。
- **TTL 默认值**：dentry/inode/目录页 1s，negative 100~250ms；本地块 probe 免费，无 TTL 需求。
- 失效 hint（store watch，best-effort）：SDK commit 发布 `inval:<fsid>:<ino>`，daemon（Invalidator）经 store Watch 收到即触发 `fuse_lowlevel_notify_inval`；daemon 自身 FUSE 写完成后经 Invalidator 异步队列去抖合并发布同一事件（写路径零阻塞）。丢失由分层验证兜底，正确性不受影响。
- 缓存对象：Dentry / Negative / Inode 属性 / 目录页 / extent plan（Host 回退用）；容量 LRU + 硬上限；daemon 重启全丢。

#### 4.3.2 NPU open 五步（"编译"）

1. **路径解析**：剥挂载前缀 → 逐级 `Lookup`（每级先 `ProbeHead` 目录块，分层验证）→ 目标 `inode_gva`。
2. **块校验+权限**：magic/self_gva/fsid/generation/CRC；uid/gid/mode；确认 FILE 类型。
3. **plan 生成**：`LoadPlan` 按 layout_version 快照压平 extent 表；valid bitmap/range → 数据段+零段标注。
4. **段表编译**：plan 压平为平坦段表（四组数组就绪形态，host 侧常驻）；`prefetch_bytes` 控制编译窗口，越界段触发 refresh。
5. **会话登记**：`session_refs++`、io_lease 启动（心跳派生，默认 30s 后台续租）。

稳态 `jsfs_submit`：段裁剪（offset≥size 直接 EOF）→ 按 chunk 二分映射（校验 layout_version/边界/rank）→ 零段设备清零不发远端拷贝 → 组装四组数组递交 `DeviceBatchCopy`（方向由底座按段判定，超限分批）。全程无控制面。

#### 4.3.3 写协议与元数据更新时机

| 阶段 | 动作 | 元数据更新 |
| --- | --- | --- |
| prepare_write | 目标范围分配/定位 extent；**数据写之前** | 写 extent 表（state=ALLOCATED）+ layout_version++ + 创建 valid 工作副本 |
| submit（写段） | 仅授权范围直写 | 无 |
| stream 同步 | 事件/等待 | 无 |
| commit | 发布 | valid 合并→权威；size/mtime/ctime 更新；layout_version 转只读 |
| close/fsync | 兜底 | 未提交 prepare 处理（abort/按配置提交）；fsync=同步全部 stream+最终 commit |

- **可见性发布点 = commit 写完 MetaBlock**；此前其他节点 getattr/读到旧 size。
- 一次 prepare/commit 可覆盖多个 submit 批次：元数据更新次数 = prepare/commit 次数（远端块每次为一次 4KiB 级写）。
- 顺序追加快路径：valid_length 推进代替 bitmap 合并；稀疏写仅分配实际写块。
- truncate：停旧写会话约束 → 更新 size/valid → 旧块 DELETING → quarantine。
- **FUSE 写（daemon）**：同步语义——分配 → 数据拷入（bounce→copy 引擎→data_gva）→ size/mtime 更新 → 返回。挂载 direct_io，无延迟回写状态。

#### 4.3.4 元数据写锁（daemon 内部，仅 EX）

- 目标：跨 daemon 的元数据块丢失更新防护——目录条目为整块重写 + sequence++（无 CAS），多挂载点并发 create/delete 同一父目录会互相覆盖。
- 键 `lock:<fsid>:<ino>`；`Acquire = store.Lease(key, ttl)`，token 即 fencing；fencing token 全局单调（store_service 内存计数器签发）；后台续租；持有者崩溃由 lease 过期自动释放。
- 加锁范围（EX，读不加锁）：mknod/mkdir/unlink/rmdir/rename 锁**父目录 ino**；truncate 锁**文件 ino**。持有时间 = 单次 FUSE op；冲突时短重试，超窗返回 EAGAIN。读一致性由失效推送 + TTL 分层验证收敛（读读天然并行）。
- 文件读写路径零控制面：数据面单写契约（C2）约束同文件唯一写者，读旧由失效链路收敛。
- 降级：未配置控制面时跳过锁、保持单写契约（单 daemon 部署无并发争用；多挂载点部署要求 store 在线，文档明示边界，见 §6.3）。

#### 4.3.5 崩溃一致性（无 journal）

- **元数据块更新 = 整块重写 + sequence++ + CRC 重算**（单写契约下无并发写）；torn write 由 CRC 检出 → 修复扫描标记损坏。
- **superblock A/B 交替提交**：半写由 CRC/sequence 择旧。
- **数据崩溃标记复用 valid bitmap**：prepare 已写 extent 表但数据未 commit 即崩溃 → 工作副本未合并 → 该区域读零（自然回滚），无需数据 journal。
- **重挂载 `repair_scan`**：扫描元数据区 CRC；孤儿 extent（无 inode 引用）回收进 quarantine；`session_refs` 按 TTL 清零；superblock 校验取新。

#### 4.3.6 路由与批量递交（数据面）

- 段映射：`chunk_index = offset >> 21`；跨 extent/跨 rank 拆段；零段设备清零、不发远端拷贝。
- 段表组织：plan 按逻辑 chunk 序与 owner_rank 排序编译，提升底座判向后的传输局部性。
- 批量递交：`DeviceBatchDesc` 四组数组整体递交，方向由底座按段地址自动判定（读写段允许混合）；单批段数超过底座单次 kernel 启动上限时由 mf_adapter 分批递交，语义不变。
- 失败语义：单批部分段失败返回段级完成详情，不把跳过段当成功；地址与范围由 plan_builder 单点构造并校验，杜绝错误输入。

---

## 5. 通信与资源模型

### 5.1 通信通路与协议选型

| 通路 | 载体 | 协议 | 用途 |
| --- | --- | --- | --- |
| NEAR→FAR（数据面） | mf_adapter（持卡客户端，AIV kernel 单边递交，Jetty 通道 star 直达 poold） | 段表递交 + WQE | 全部数据搬运（host 用户内存经 MR 由 kernel DMA 直读） |
| NEAR→FAR（simu 数据面） | simu_adapter（TCP 通道） | 段表递交（数据经 TCP） | WSL 全链路功能验证 |
| NEAR↔poold | TCP + 自研二进制帧（复用 control 帧） | POOL_CREATE/JOIN/RENEW/LEAVE/ALLOC(block)/LINK/INFO | 池生命周期、rank 槽租约、block 发号、链路身份交换 |
| daemon/SDK↔store_service | TCP + 自研二进制帧（`control/src/frame.cc`） | GET/SET/CAS/LEASE/RENEW/RELEASE/WATCH/SCAN | bootstrap 发现、成员、锁、fencing、失效发布（含 daemon 间失效扇出） |
| FUSE | /dev/fuse（libfuse3 lowlevel） | 内核协议 | Host POSIX 应用 |

### 5.2 控制面、数据面分离

- 控制面（host CPU）：元数据操作、缓存、集群、锁——全部 JSFS 自有代码与协议；daemon 之间不互联，store_service 为唯一协调点。
- 数据面（NPU 直驱，star 拓扑）：`IPoolBackend` 一层之后是设备引擎（mf_adapter→DeviceWheel→AIV kernel 单边递交，对端恒 poold 的 FAR 资源），JSFS host 不触碰数据；simu 后端同构（TCP 通道承载）。
- 池服务（jsfs_poold，FAR 端）：池生命周期、rank 租约、block 发号与**资源供给**的权威；与 store 职责正交、进程独立。
- store_service 可停：停用后系统退化为 probe-only 模式，功能完整，仅丢失失效 hint 提速与元数据互斥（单写契约兜底）。poold 不可停：FAR 资源供给与分配依赖其在线（数据面通道对端即 poold，稳态递交路径均可达 FAR）。

### 5.3 资源生命周期

| 资源 | 创建 | 释放 | 兜底 |
| --- | --- | --- | --- |
| 池（单池） | mkfs 经 poold POOL_CREATE（FAR 资源就绪） | 集群级 destroy（独立管理操作，非 FS free） | — |
| FAR 资源段 | poold 启动/POOL_CREATE（host 段 mmap + 持卡 aclrtMalloc HBM，MR 注册） | poold 退出/destroy | 池易失（§6.3） |
| rank 槽租约 | poold POOL_JOIN（renew ttl/3 保活） | POOL_LEAVE / 租约 TTL 超时 sweep 回收 | 同节点多进程互斥由服务端保证 |
| block（1GB） | `Allocate`（poold 发号，owner_far_id 预留）+ NEAR 端 MetaAllocator 缓存 | V1 不归还池；FS 内复用 | 进程退出 block 语义随池生命周期 |
| slice（block 内细分） | MetaAllocator 本地分配 | quarantine → freemap 复用 | 修复扫描 |
| MetaBlock/页 | 分配器（4KiB/16KiB） | unlink→quarantine（inode 永久） | 修复扫描 |
| 数据块 | prepare/写路径 | DELETING→quarantine→freelist | 修复扫描 |
| SDK 会话 | jsfs_open | jsfs_close | io_lease TTL（30s） |
| 平坦段表 | open/refresh 编译 | refresh 替换/会话结束 | stream 序 |
| 锁 | Acquire | Release（先删 lease 再收续租线程）/ TTL | lease 过期 |
| bounce 缓冲 | daemon 启动注册（如 512MiB） | daemon 退出 | 信号量限流防打满 |

---

## 6. 异常与容错设计

### 6.1 故障处理矩阵

| 故障 | 检测 | 处理与恢复 | 数据影响 |
| --- | --- | --- | --- |
| FUSE daemon 崩溃 | 进程监控 + systemd 重启 | 本机重新挂载；session_refs 由 TTL 递减；未提交写丢弃 | 其他节点不受影响 |
| 训练进程崩溃 | stream 资源本机清理 + 会话 TTL | session_refs 递减；未 commit 数据为无效区（读零） | 已 commit 数据保留 |
| FAR（poold）失效 | 连接/超时、通道错误 | 在线成员续租失败释放 rank；新分配/新 join 失败；数据面通道对端不可达（递交返回错误）；已 commit 数据随 FAR 资源存续 | 池易失边界（§6.3）：poold 进程重启后资源重建，池须重建格式化 |
| 元数据块 CRC 损坏（torn write） | 读取校验失败 | 该块标记损坏；涉及文件 EIO；repair 确认模式修复 | 该 inode 元数据可能丢失 |
| store_service 失效 | 连接/超时 | 锁不可用（单写契约兜底）、失效 hint 停止；元数据链路照常（probe-only 降级） | 功能降级，正确性不变 |
| jsfs_poold 失效 | 连接/超时 | 同 FAR（poold）失效行：资源供给/分配/租约/通道对端全部依赖 poold 在线 | 功能停摆（非降级）：FAR 端单点 |
| NPU 卡失效 | runtime/stream 错误 | 该卡队列失败并释放会话；其他卡继续 | 远端已 commit 数据不受影响 |
| Allocate 失败 | 返回 ENOSPC/EIO | 不修改业务元数据；换 rank 重试；slab 预取兜底 | 无部分提交 |
| 地址与范围错误 | 段被跳过或读写错块 | plan_builder 单点构造并校验；probe 边界校验；段完成统计；不把跳过段当成功 |
| 旧布局计划引用新块 | probe ESTALE | refresh 重新编译 | quarant­ine 等待期防写入串块 |

### 6.2 挂载与恢复流程

1. **mkfs**（tools/mkfs，leader 约束下执行）：建池参数确认 → 分配 superblock A/B、root MetaBlock、根目录页、初始 slice → 写 superblock → 发布 bootstrap 定位（store_service：fsid→superblock GVA）。
2. **挂载**：daemon 加入单池 → 读 A/B superblock（校验+sequence 择新）→ 拉取成员表/epoch → `repair_scan`（可选/首挂载强制）→ 启 FUSE 与控制面注册。
3. **卸载**：停新请求 → 完成或中止写事务 → 会话清零 → checkpoint（superblock 收尾提交）→ 退出；池 destroy 由独立管理操作执行。

### 6.3 可靠性边界（明示声明）

- **池易失**：节点/池内存内容丢失即数据丢失；JSFS 不承诺掉电持久化，不可丢失数据须由上层复制到持久介质。
- **单副本数据块**：FAR 失效致其上数据块丢失；需要副本的场景在上层处理，JSFS 数据面不引入复制路径。
- **元数据单副本**：元数据块损坏（CRC 无法恢复）即该 inode 元数据丢失；repair 仅在"结构可推断"时修复。
- **单写契约非强制**：同文件并发写（违反契约）行为未定义；跨 daemon 的目录级并发写由元数据写锁防护（store 在线时），store 离线时多挂载点元数据并发为未定义。

---

## 7. 并发与同步设计

### 7.1 一致性模型

| 对象 | 同步机制 | 说明 |
| --- | --- | --- |
| 同一文件并发写 | 应用单写契约 | 契约是正确性前提；文件读写不加锁（锁不对外暴露） |
| 目录/元数据并发写（跨 daemon） | 元数据写锁（daemon 内部，EX） | store 在线时防丢失更新；离线时单写契约兜底 |
| MetaBlock 单写者更新 | 无锁整块重写 + sequence++ | 契约下无并发写；跨节点目录写者互斥靠元数据写锁 |
| 缓存与权威一致 | 分层验证：本地块逐次 probe；远端块 TTL-first | 本地块强一致；远端普通查询有界陈旧 |
| 分配器 | slice 所有权（进程内锁即可） | 零跨节点共享状态 |
| NPU 数据 I/O | 每卡/每 stream 无共享锁 | 稳态零全局同步 |
| 请求幂等 | 控制操作可重入（操作幂等或以 sequence 判重） | 超时重试安全 |

### 7.2 daemon 内锁策略

- 缓存表：分片（按 ino 哈希 64 shard）读写锁；条目内 `std::shared_mutex`。
- FUSE 请求处理：线程池（非协程池），每连接 per-thread dispatch；写路径持 per-inode 写 gate（对齐 3FS InodeIoGate 思路，防 read-write 竞态窗口）。
- 控制面回调（store watch）：独立线程，回调只投递事件，不做元数据操作。

### 7.3 缓存条目状态机

```
VALID --TTL 到期（远端块）--> PROBING --头未变：续期--> VALID
                                   --头变化：整块重载--> VALID
VALID --probe 失效（本地块/strict）--> EXPIRING --重载完成--> VALID
  |                                              |
  +--引用计数>0 拒绝回收                          +--重载失败：保留旧载荷仅诊断，不延长内核超时
VALID --失效 hint--> INVALIDATING（清内核缓存）--> DEAD（引用归零释放）
```

### 7.4 原子与屏障

- probe 判定与缓存载荷使用绑定在同一把条目锁内，避免 TOCTOU。
- MetaBlock sequence 递增与 CRC 写入顺序固定（sequence 先于 CRC 生效）；读取先 CRC 后使用。
- 跨节点可见性：池 copy 完成即发布（底座保证传输完成语义）；无 CPU 缓存一致性假设。

---

## 8. 测试方案

### 8.1 单元测试（无卡可跑）

| 组 | 用例 |
| --- | --- |
| layout_codec | superblock/MetaBlock/ExtentRecord/目录页编解码对照模型；CRC；保留字段非零拒绝 |
| dir_tree | 哈希冲突完整名比较、分裂合并、readdir cookie 稳定性、EAGAIN |
| extent_tree | 内联→树迁移、valid_range/bitmap 转换、truncate 语义 |
| allocator | slice 所有权隔离、quarantine TTL、ABA 防护、水位预取 |
| meta_access | probe 命中/失效、torn write 注入（CRC 失败路径） |
| cache | 分层验证：本地 probe、远端 TTL-first、过期续期、后台 probe、strict、负缓存、失效 hint |
| pool_shm | 池语义（join/allocate/copy/跨 rank 边界/batch）——经 in-process PoolServer 集中分配 |
| pool_service | POOL_CREATE/JOIN（rank 互斥与自动分配）/ALLOC（GVA 公式与容量）/续租/过期回收/LEAVE |
| cabi | C ABI 全语义（init/open/submit/commit/refresh/close）——三件套 fixture（in-process store+poold+记录 4 段） |
| mf_device | 无 JSFS_DEVICE_ID/JSFS_MF_FATBIN 的 Join 拒绝（EINVAL）、库缺失（ENODEV） |

### 8.2 集成测试（多进程，三件套基线）

- in-process store + poold + mkfs（`--store`/`--poold`）+ fork daemon 的全链路互操作：跨 daemon create/lookup/unlink 可见性；统一 inode_id；SDK↔FUSE 互操作（submit/commit/refresh/失效）。
- 双 daemon 元数据互斥（元数据写锁，§4.3.4）；daemon 各自 poold join 自动取 rank。
- 锁与集群：Acquire/Renew/TTL 释放/持有者崩溃/leader 选举/成员失效检测。
- 故障注入：daemon kill、store_service kill、CRC 注入、请求超时重试幂等。
- 部署件与分发：`deploy/deploy_selftest.sh`（三件拉起→mount→写读→status→umount→teardown 全链路）与 `script/run_pkg_maker/pkg_selftest.sh`（.run 打包→安装→校验→卸载）纳入 ctest（jsfs.deploy / jsfs.pkg）。
- 性能基线：`jsfs_bench`（copy=引擎批量拷吞吐、meta=Lookup/ReadBlock 延迟分位、fuse=顺序带宽与小 IO 延迟），ctest 冒烟 jsfs.bench（三件套 fixture）。
- python 互操作：wheel 构建 + examples/py_training.py 端到端（it_python）。

### 8.3 真机测试（门控，目标机型）

- `test_mf_pool`（批量段表引擎 12 用例，段递交 own-rank device 带/own host↔device 语义）：无 `JSFS_MF_FATBIN`/`JSFS_DEVICE_ID` 时 ctest SKIP 77，真机带 env 全量执行。
- `run_mf_pool_it.sh`（双进程跨 rank 段递交）：jsfs_poold + 两个 `mf_rank_probe` 进程（submit 端写 pattern 并递交、verify 端校验对端到达），同门控 77。
- 崩溃注入：prepare 后 kill（读零回滚）、commit 后 kill（已发布）、torn superblock（A/B 择旧）。
- 性能口径（§2.4：copy/meta/fuse 三 suite）与 24h 长稳（无泄漏、无版本漂移）。

### 8.4 发布准入

- 单测/集成全绿；examples 仅依赖公开头的 CI 规则生效。
- 实机：≥2 节点、≥2 FAR rank、≥2 卡共享读写（目标机型，A2/A3/A5 等）；稳态 NPU I/O 跟踪证明零控制面/零 Host 拷贝。
- 故障注入恢复到已提交状态；未验证能力（如 56-bit 大跨度）默认拒绝启用。

---

## 9. 依赖与环境

| 项 | 要求 |
| --- | --- |
| 硬件 | 昇腾服务器/超节点（A2/A3/A5 等支持 Device RDMA / Device UB 的机型）；开发/CI 可无卡（simu 后端全链路） |
| 后端 | simu：零外部依赖（FAR 化 + TCP 通道，WSL 全链路默认）；mf：JSFS_WITH_MF=ON（libascendcl/libhcomm，CANN ≥ 9.2.1 asccomm 头，仅真机环境编译，设备轮唯一执行形态）；AscendC fatbin 面向 SOC_VERSION 编译（默认 ascend950pr_9599，`-D SOC_VERSION=` 可覆盖，板型经 `npu-smi info -t board -i <id>` 确认） |
| 池服务 | jsfs_poold 独立进程（默认端口 7789）；mkfs `--store`/`--poold` 必填 |
| CANN | 仅可选目标编译期需要（mf kernel、真机测试）；公开头零 CANN 依赖 |
| FUSE | libfuse3（lowlevel API，fuse3 pkg-config / libfuse3-dev）；部署必装，configure 缺失即 FATAL 终止 |
| 构建 | CMake ≥ 3.20；C++20；pybind11（python wheel，JSFS_WITH_PYTHON 默认 ON，缺失 FATAL，显式 OFF 可跳；经 `python3 -m pybind11 --cmakedir` 与解释器配套发现，Python ≥ 3.12 需 pybind11 ≥ 2.11.2）；控制面/池服务为自研二进制帧（无 protobuf）；单测内置轻量 harness。可选组件门控原则：显式开启（JSFS_WITH_MF/JSFS_WITH_PYTHON）后依赖缺失一律 FATAL，不做静默降级 |
| 平台 | Linux（aarch64 优先），glibc ≥ 2.28 |

---

## 10. 风险与对策

| 风险 | 影响 | 对策 |
| --- | --- | --- |
| 应用未遵守单写契约 | 元数据丢失更新、目录覆盖、旧计划写新块 | 文档/SDK 强约束；诊断模式检测多写会话；目录级互斥由 daemon 元数据写锁防护；不宣称完整 POSIX 并发 |
| GVA 被 Host 当指针解引用 | 56-bit 环境段错误/非可移植 | `jsfs::Gva` 封装无 operator*；内部适配接口边界；代码评审+静态检查 |
| inode GVA 复用 ABA | 旧缓存/旧计划指向新文件 | V1 永久 quarantine；数据块复用等待期覆盖 probe/内核/会话/计划全部窗口 |
| ralloc extend 频繁 | 组更新抖动，控制时延放大 | slab 高水位预取（64/256MiB 基线）；每 GiB extend 指标与容量规划 |
| NPU 写未 commit | 数据已写但 size/valid 未发布 | prepare/commit 状态机强制；close 检查；崩溃后读零回滚 |
| TTL 窗口陈旧镜像 | 跨节点查不到新文件/读到旧属性 | open/prepare/commit 强制重验证；负缓存短 TTL；strict 模式 TTL=0 |
| store_service/lock 单点 | 锁/hint 不可用 | 正确性不依赖（probe-only 降级）；生产 3 实例冷备 |
| 元数据块 torn write | inode 元数据损坏 | 整块重写+CRC；修复扫描；明示单副本边界 |
| 大文件段表过大 | 内存占用/编译时间 | prefetch 窗口；越界 refresh；压缩段表示 |
| 地址与范围错误 | 段被跳过或读写错块 | plan_builder 单点构造并校验边界；段完成统计；联调期强制校验 |
| 56-bit/大地址跨度 | GVA 不一致风险 | 基线限制单池 ≤32TiB；超限为后续专项 |

---

## 11. 工作量与排期

| 里程碑 | 交付物 | 退出条件 |
| --- | --- | --- |
| M1 池抽象与寻址（~2w） | `IPoolBackend` + posix_shm_adapter + `common`（Gva/Status/codec）；GVA→ptr/copy 原语 | 单测全绿；多进程"伪池"共享读写打通 |
| M2 元数据子系统（~3w） | superblock/metablock/dir_tree/extent_tree/allocator/repair_scan；mkfs 工具 | 字节布局对照模型测试；多进程目录树共享；quarantine/ABA 用例通过 |
| M3 FUSE daemon（~3w） | fuse_ops 全集 + inode_cache（分层验证）+ data_host 回退 + session | POSIX 子集集成测试；分层验证/TTL/strict 行为符合 §4.3.1 |
| M4 NPU 数据面（~3w） | plan_builder/npu_io/stream_mgr/cabi；mf_adapter（GVA 编址 + 批量段表引擎 + DeviceWheel 设备轮） | mock 全链路通过（含 daemon↔SDK 互操作）；引擎语义用例集（shm 同构）全绿；设备轮真机跑通同构用例 |
| M5 控制面与 Python（~2w） | store_service/cluster/lock（自研帧）；SDK store_url bootstrap + daemon 失效链路（Invalidator）+ daemon 元数据写锁；pybind11 wheel | 锁/成员/失效 hint 集成测试；双 daemon 元数据互斥；降级模式验证；python 示例通过 |
| M5+ 池服务化 | jsfs_poold（pool_service 模块：POOL_CREATE/JOIN/RENEW/LEAVE/ALLOC/INFO）+ rank 槽租约 + 集中分配 + posix_shm 转正全链路默认 + mf 设备轮唯一化 + `pool:<fsid>` 记录 4 段 + store_url 必填（env 回退删除）+ JSFS_DEVICE_ID 独立语义 | pool_service 单测（rank 互斥/自动分配/续租/过期回收/容量语义）；全部单测与集成测试切三件套基线；ctest 全绿 |
| M6 真机实测与长稳（~2w） | 真机测试（test_mf_pool/run_mf_pool_it 门控 77）+ 性能三口径基线（`jsfs_bench`）+ 部署件（deploy/ + systemd 三单元 + `.run` 安装包含 jsfs_poold） | 发布准入（§8.4）全部满足 |

**人力**：核心 2 人 × 13 周量级；关键路径为 M2→M3（元数据正确性）与 M4（数据面闭环）。

---

## 附录 A：组件接口对照

| 调用方 | 组件 | 说明 |
| --- | --- | --- |
| mkfs/daemon/SDK | `jsfs_poold`（pool_service） | POOL_CREATE 建池；POOL_JOIN 取 rank 槽租约（renew 保活）；POOL_ALLOC 集中分配（GVA 公式编址） |
| daemon/SDK | `jsfs_store`（control） | bootstrap 发现（`pool:<fsid>` 记录 4 段）、成员、锁（fencing）、失效发布 |
| SDK 数据面 | `IPoolBackend::DeviceBatchCopy`（mf_adapter→DeviceWheel） | 四组数组直传，AIV kernel 单边递交，方向按段自判 |
| WSL 全链路 | `IPoolBackend::DeviceBatchCopy`（simu_adapter，TCP 通道） | 循环 memcpy 同构语义（回归/CI） |
| Host POSIX | `/dev/fuse`（libfuse3 lowlevel） | 内核协议路径 |

## 附录 B：评审检查清单

- [ ] 全量禁止 Host 解引用 GVA；inode_id/FUSE nodeid/st_ino 与 generation 一致
- [ ] 稳态 NPU submit 是否零控制面、零 Host 数据拷贝（跟踪验证口径）
- [ ] prepare/commit 是否构成完整写闭环；fsync/close 是否等待 stream 后 commit
- [ ] 分层验证是否符合设计：本地块逐次 probe、远端块 TTL-first、控制操作强制重验证；FUSE 超时是否 ≤ daemon TTL
- [ ] quarantine 是否覆盖缓存/内核引用/会话/NPU 旧计划；V1 inode 是否确实不复用
- [ ] 崩溃恢复是否到达"最后完整 CRC/超级块"状态；单写契约边界是否在文档明示
- [ ] FS 控制面是否完全自研（未复用 ralloc 内部 RPC）；store 降级是否无损正确性
