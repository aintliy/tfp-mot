# tfp_mot — openGauss MOT 协同管理扩展

> 一个协同管理扩展，为堆表创建并管理 MOT（Memory-Optimized Table，内存优化表）镜像，
> 使 openGauss 优化器能把热点 SELECT 流量路由到内存引擎，而 DML 流量仍写回堆表。
>
> `tfp_mot` 是更大的 TimeFluxPlus（`tfp`）插件套件中的一个子组件。它消费
> `tfp_predictor` 产生的热度信号，并对外暴露 SQL/C++ API，供套件中的其他模块
> 用来提升、降级和监控 MOT 镜像。

[English version](README.md)

## tfp_mot 能做什么

- **镜像生命周期** — 注册堆表、提升为 HOT（`CREATE FOREIGN TABLE` 镜像）、
  降级回 COLD、或完全注销。
- **写扇出** — 在源表上建立触发器，把 INSERT/UPDATE/DELETE 转发到 MOT 镜像，
  堆表仍然是权威的写入目标。
- **读路由** — 通过 `ExecutorStart_hook` 改写查询的 `rtable` 条目，使热点 SELECT
  从镜像读取。
- **模式同步** — `ALTER TABLE` 时自动删除并重建镜像；`DROP TABLE` 时自动清理镜像。
- **资源守卫** — 通过 `max_mirrors` 数量上限和基于内存的软限制，防止 MOT 耗尽服务器资源。
- **MOT 重启后重新填充** — 如果 HOT 镜像在 MOT 引擎重启后丢失数据，`tfp_mot`
  会从源表重建镜像。

## 快速开始

```sql
-- 1. 安装 MOT FDW。
--    生产环境（单节点、开启 MOT 的 openGauss）：
--      CREATE EXTENSION mot_fdw;
--    测试环境（无 MOT 内核）：
--      CREATE EXTENSION tfp_mot_fdw;
CREATE EXTENSION mot_fdw;
CREATE SERVER mot_server FOREIGN DATA WRAPPER mot_fdw;

-- 2. 创建 tfp_mot。必须先加载并创建 tfp_predictor，
--    因为 tfp_mot 从共享内存读取热度。
CREATE EXTENSION tfp_mot;

-- 3. 创建源表。
CREATE TABLE public.sensor_data (
    id   integer PRIMARY KEY,
    val  double precision,
    ts   timestamp DEFAULT now()
);

-- 4. 注册为镜像源表。
SELECT tfp_mot.register_table('public.sensor_data');

-- 5. 执行一次 tick。状态机会把源表提升为 HOT。
--    v0.2 的 tick 使用合成热度值；生产流程由 tfp_predictor 的热度驱动。
SELECT tfp_mot.tick();

-- 6. 查看注册表和动作日志。
SELECT * FROM tfp_mot.mirror_list();
SELECT * FROM tfp_mot.action_log(0)
 WHERE table_oid = 'public.sensor_data'::regclass;

-- 7. 注销（删除镜像；幂等）。
SELECT tfp_mot.unregister_table('public.sensor_data');
```

## 单节点 MOT 要求

`tfp_mot` 面向**开启 MOT 的单节点 openGauss 部署**。使用前请确认或配置以下事项：

1. **使用 `--enable-mot` 构建 openGauss。**
   真实的 `mot_fdw` 只有在 configure 阶段启用 MOT 时才会静态链接到 `gaussdb` 中。

2. **`postgresql.conf` 中设置 `enable_mot_server = on`。**
   否则 `CREATE FOREIGN TABLE ... SERVER mot_server` 会失败，因为 MOT 引擎未初始化。

3. **关闭增量检查点。**
   MOT 与 `enable_incremental_checkpoint = on` 不兼容，需设置为：
   ```ini
   enable_incremental_checkpoint = off
   ```

4. **`shared_preload_libraries` 的加载顺序。**
   `tfp_predictor` 必须排在 `tfp_mot` **之前**，因为 `tfp_mot` 启动时要挂载 predictor 的共享内存：
   ```ini
   shared_preload_libraries = 'tfp_predictor, tfp_mot'
   ```

5. **允许 `mot_mirror_source` 外表选项。**
   原生 openGauss 会拒绝未知 FDW 选项。在 openGauss-server 根目录运行
   `patches/mot-fdw-allow-mot-mirror-source.sh apply`，然后重新构建。

6. **MOT 不兼容类型。**
   源表使用 `text`、大字段 `bytea` 或 `DEFAULT` 表达式会导致镜像创建失败。
   可变长文本建议使用 `varchar(N)`。

## 面向其他 tfp 模块的 API

`tfp_mot` 不是独立产品；它旨在被 TimeFluxPlus 套件中的其他模块编排。
集成接口被刻意设计得很小：

### SQL API（编排器首选）

| 函数 | 调用方用途 |
|------|-----------|
| `tfp_mot.register_table(source regclass)` | 把源表加入镜像注册表。幂等。 |
| `tfp_mot.unregister_table(source regclass)` | 移除源表；若存在镜像则删除。 |
| `tfp_mot.tick()` | 对所有已注册源表运行一次决策循环。可由调度器在 predictor 热度更新后调用。 |
| `tfp_mot.mirror_list()` | 读取当前注册表（状态、镜像 OID、TTL、cooldown）。 |
| `tfp_mot.action_log(since_us)` | 审计状态转移、错误和资源守卫决策。 |
| `tfp_mot.refresh_cache()` | 强制每个后端从 `pg_foreign_table` 重新加载注册表。适用于批量 DDL 或崩溃恢复后。 |
| `tfp_mot.status()` | 查看引擎接线状态（`ON` / `DRY_RUN` / `WIRING_LOST` / `OFF`）。 |

其他模块典型的编排循环如下：

```sql
-- 1. 注册感兴趣的源表。
SELECT tfp_mot.register_table('public.table_a');
SELECT tfp_mot.register_table('public.table_b');

-- 2. 让 predictor 更新共享内存中的热度，然后驱动 tfp_mot。
SELECT tfp_mot.tick();

-- 3. 查询结果。
SELECT source_oid, mirror_oid, state FROM tfp_mot.mirror_list();
```

### C++ API（同一后端内的扩展使用）

运行在同一后端进程内的扩展可通过单例引擎访问各子组件：

```cpp
#include "timeflux_mot_engine.hpp"
#include "timeflux_mot_mirror_manager.hpp"

using namespace timeflux::mot;

MotEngine::instance().ensure_attached();
MirrorManager* mm = MotEngine::instance().mirror_manager();
mm->register_source(source_oid, source_name);
```

`MotEngine` 暴露的核心组件：

| 组件 | 职责 | 典型调用方 |
|------|------|-----------|
| `TableRegistry` | 内存中的镜像目录（source → mirror OID、状态、TTL）。 | 调度器、监控界面。 |
| `MirrorManager` | 状态机：提升/降级/重同步/重新填充。 | 调度器（通过 `tick()`）、DDL hook。 |
| `ResourceGuard` | `would_exceed_after_promote`、`prune_to_fit`、软限制探测。 | 调度器、准入控制器。 |
| `Router` | 改写 `QueryDesc->plannedstmt->rtable` 实现读路由。 | `ExecutorStart_hook`。 |
| `SchemaSyncer` | 响应 `ALTER TABLE` / `DROP TABLE`。 | 事件触发器 / OAT_DROP hook。 |

### 与 tfp_predictor 的协作

`tfp_mot` **不自己计算热度**。它通过 `MotEngine::attach_shmem()` /
`ensure_attached()` 读取 `tfp_predictor` 的共享内存。predictor 写入逐表热度值；
`tfp_mot.tick()` 读取这些值并运行提升/降级决策表。

如果未加载 `tfp_predictor`，`tfp_mot` 会退回到合成热度值，仍然可以工作，
但提升/降级决策不会反映真实负载模式。

### 与优化器和执行器的协作

- **读路由**是透明的：`tfp_mot` 安装 `ExecutorStart_hook`，当源表为 HOT 且查询为
  普通 SELECT 时，将 `rte->relid` 从源表 OID 改写为镜像 OID。
- **写扇出**通过在源表上建立 BEFORE row 触发器实现。触发器调用
  `tfp_mot_trigger_write_mirror`，反序列化 `NEW`/`OLD` 并通过 SPI 对镜像执行 DML。
- **模式同步**通过 `ddl_command_end` 事件触发器（`ALTER TABLE`）和
  `OAT_DROP` 对象访问 hook（`DROP TABLE`）实现。

## 状态机

`tfp_mot` 为每个已注册源表维护六种状态之一：

```
UNKNOWN ──register──► COLD ──promote──► HOT
                       ▲                │
                       │               demote
                       │                ▼
                    COOLDOWN ◄──────────┘
                       ▲
                       │ RESYNC（ALTER TABLE）
                       │
                      HOT ──schema drift──► RESYNC

HOT + 镜像为空 + 源表非空 ──► REPOPULATE ──► HOT
```

- `UNKNOWN` — 尚未注册。
- `COLD` — 已注册但未创建镜像。
- `HOT` — 镜像存在，可用于读流量。
- `RESYNC` — `ALTER TABLE` 后正在重建镜像模式。
- `COOLDOWN` — 后端操作失败；在冷却时间内跳过该源表。
- `REPOPULATE` — MOT 重启后发现 HOT 镜像为空，正从源表重新填充。

## 与集成相关的 GUC

将 `tfp_mot` 接入更大系统时，以下几个 GUC 尤为重要：

| GUC | 默认值 | 含义 |
|-----|--------|------|
| `timeflux_mot.enabled` | `on` | 总开关。设为 `off` 时所有 SQL API 均为空操作。 |
| `timeflux_mot.dry_run` | `off` | 设为 `on` 时只记录决策，不真正创建或删除镜像。 |
| `timeflux_mot.resource.max_mirrors` | `32` | HOT 镜像数量硬上限。 |
| `timeflux_mot.resource.mot_soft_limit_pct` | `0.85` | 触发软限制闸门的 MOT 内存比例。 |
| `timeflux_mot.read_routing.enabled` | `off` | 启用 `ExecutorStart_hook` 改写。 |
| `timeflux_mot.write_fanout.enabled` | `on` | 启用源表上的 BEFORE row 触发器。 |
| `timeflux_mot.schema_sync.enabled` | `on` | 启用 `ALTER TABLE` / `DROP TABLE` hook。 |

查看完整列表及当前值：

```sql
SELECT * FROM tfp_mot.guc_show();
```

## 故障排查

| 现象 | 可能原因 | 检查项 |
|------|---------|--------|
| `register_table` 返回 `f` | 引擎处于 `OFF` 或 `WIRING_LOST`；MOT 未启用；源表含不兼容类型。 | `SELECT * FROM tfp_mot.status();` |
| `CREATE FOREIGN TABLE` 报错 `invalid option "mot_mirror_source"` | 未打内核补丁。 | 在 openGauss-server 根目录运行 `patches/mot-fdw-allow-mot-mirror-source.sh apply` 后重新构建。 |
| `tick()` 返回 0 | 没有注册源表，或 `timeflux_mot.enabled = off`。 | `SELECT * FROM tfp_mot.mirror_list();` |
| 读流量未走镜像 | 读路由未开启、源表不是 HOT、或查询不是普通 SELECT。 | `EXPLAIN (VERBOSE) SELECT ...` |
| 重启后镜像为空 | MOT 本身行为；执行 `tfp_mot.tick()` 进入 `REPOPULATE` 重新填充。 | `SELECT * FROM tfp_mot.action_log(0);` |
| 软限制闸门过早触发 | `max_mot_global_memory` 比例与硬编码的 0.80 不一致。 | 调整 `timeflux_mot.resource.mot_soft_limit_pct`。 |

## 项目结构

```
contrib/TimeFluxPlus/mot/
├── Makefile                  — 构建 tfp_mot.so
├── tfp_mot.control           — 扩展控制文件
├── sql/tfp_mot--1.0.sql      — 扩展 SQL
├── License                   — Mulan PSL v2 许可证文本
├── include/                  — 纯 C++ 公共头文件
├── src/                      — 纯 C++ + openGauss SPI 实现
├── test/                     — 单元测试 + 集成测试
└── README.md / README.zh-CN.md — 英文版与中文版说明
```

## 如何构建与运行

```bash
# 必需的环境变量。
export PGDATA=/home/omm/openGauss/data_mot
export TFP_SRC=/home/omm/openGauss/openGauss-server/contrib/TimeFluxPlus/mot
export TFP_BUILD="$TFP_SRC"   # 树内构建

# 仅安装：构建、启动、加载扩展（服务器保持运行）。
bash "$TFP_SRC/harness/install.sh"

# 或运行完整验证流程（安装 + 测试 + 停止）。
bash "$TFP_SRC/harness/init.sh"
```

初始化全新的 MOT 数据目录：

```bash
export PGDATA=/home/omm/openGauss/data_mot
bash "$TFP_SRC/harness/setup-fresh-pgdata.sh"
# 然后安装 tfp_mot：
bash "$TFP_SRC/harness/install.sh"
```

## 许可证

`tfp_mot` 采用与父项目 openGauss 相同的许可证：木兰宽松许可证，第 2 版
（Mulan PSL v2）。完整的中英文双语许可证文本见 [`License`](License) 文件。
