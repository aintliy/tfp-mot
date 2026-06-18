# tfp_mot — openGauss MOT Co-Management Extension

> A co-management extension that creates and manages MOT (Memory-Optimized
> Table) mirrors of heap-resident source tables, so the openGauss planner
> can route hot SELECT traffic to the in-memory engine and DML traffic
> back to the heap.
>
> `tfp_mot` is designed as a sub-component of the larger TimeFluxPlus
> (`tfp`) plugin suite. It consumes heat signals produced by
> `tfp_predictor` and exposes SQL/C++ APIs that the rest of the suite
> can use to promote, demote, and monitor MOT mirrors.

[中文版](README.zh-CN.md)

## What tfp_mot does

- **Mirror lifecycle** — register a heap table, promote it to HOT
  (`CREATE FOREIGN TABLE` mirror), demote it back to COLD, or unregister
  it completely.
- **Write fanout** — a trigger on the source table forwards
  INSERT/UPDATE/DELETE to the MOT mirror while the heap remains the
  write target of record.
- **Read routing** — an `ExecutorStart_hook` rewrites query `rtable`
  entries so hot SELECTs read from the mirror.
- **Schema sync** — on `ALTER TABLE`, the mirror is dropped and recreated
  with the new schema; on `DROP TABLE`, the mirror is cleaned up.
- **Resource guard** — enforces a `max_mirrors` count cap and a
  memory-based soft limit so MOT usage does not exhaust the server.
- **Repopulate after MOT restart** — if a HOT mirror loses its rows after
  a MOT engine restart, `tfp_mot` rebuilds it from the source table.

## Quick start

```sql
-- 1. Install the MOT FDW.
--    Production (single-node openGauss with MOT enabled):
--      CREATE EXTENSION mot_fdw;
--    Test environment (no MOT kernel):
--      CREATE EXTENSION tfp_mot_fdw;
CREATE EXTENSION mot_fdw;
CREATE SERVER mot_server FOREIGN DATA WRAPPER mot_fdw;

-- 2. Create tfp_mot. tfp_predictor must already be loaded and its
--    extension created because tfp_mot reads heat from shared memory.
CREATE EXTENSION tfp_mot;

-- 3. Create a source table.
CREATE TABLE public.sensor_data (
    id   integer PRIMARY KEY,
    val  double precision,
    ts   timestamp DEFAULT now()
);

-- 4. Register it for mirroring.
SELECT tfp_mot.register_table('public.sensor_data');

-- 5. Run a tick. The state machine promotes the source to HOT.
--    In v0.2 the tick uses a synthetic heat value; production flows
--    are driven by tfp_predictor heat.
SELECT tfp_mot.tick();

-- 6. Inspect the registry and action log.
SELECT * FROM tfp_mot.mirror_list();
SELECT * FROM tfp_mot.action_log(0)
 WHERE table_oid = 'public.sensor_data'::regclass;

-- 7. Unregister (drops the mirror; idempotent).
SELECT tfp_mot.unregister_table('public.sensor_data');
```

## Single-node MOT requirements

`tfp_mot` targets a **single-node openGauss deployment with MOT enabled**.
Before using it, verify or apply the following:

1. **Build openGauss with `--enable-mot`.**
   The real `mot_fdw` is statically linked into `gaussdb` only when MOT
   is enabled at configure time.

2. **`enable_mot_server = on` in `postgresql.conf`.**
   Without this, `CREATE FOREIGN TABLE ... SERVER mot_server` fails
   because the MOT engine is not initialized.

3. **Disable incremental checkpoint.**
   MOT is incompatible with `enable_incremental_checkpoint = on`. Set:
   ```ini
   enable_incremental_checkpoint = off
   ```

4. **Load order in `shared_preload_libraries`.**
   `tfp_predictor` must be loaded **before** `tfp_mot` because
   `tfp_mot` attaches to predictor-shared memory at startup:
   ```ini
   shared_preload_libraries = 'tfp_predictor, tfp_mot'
   ```

5. **Allow the `mot_mirror_source` foreign-table option.**
   Stock openGauss rejects unknown FDW options. Run
   `patches/mot-fdw-allow-mot-mirror-source.sh apply` from the
   openGauss-server root and rebuild.

6. **MOT-incompatible types.**
   Source tables using `text`, large `bytea`, or `DEFAULT` expressions
   will fail mirror creation. Prefer `varchar(N)` for variable-length
   text.

## API for other tfp modules

`tfp_mot` is not a standalone product; it is meant to be orchestrated by
other TimeFluxPlus modules. The integration surface is intentionally
small:

### SQL API (preferred for orchestrators)

| Function | Purpose for callers |
|----------|---------------------|
| `tfp_mot.register_table(source regclass)` | Add a source table to the mirror registry. Idempotent. |
| `tfp_mot.unregister_table(source regclass)` | Remove a source table and drop its mirror if present. |
| `tfp_mot.tick()` | Run one decision pass over all registered sources. Call periodically from a scheduler or after predictor heat updates. |
| `tfp_mot.mirror_list()` | Read the current registry (state, mirror OID, TTL, cooldown). |
| `tfp_mot.action_log(since_us)` | Audit state transitions, errors, and resource-guard decisions. |
| `tfp_mot.refresh_cache()` | Force every backend to reload the registry from `pg_foreign_table`. Useful after bulk DDL or crash recovery. |
| `tfp_mot.status()` | Inspect engine wiring state (`ON` / `DRY_RUN` / `WIRING_LOST` / `OFF`). |

A typical orchestration loop from another module looks like:

```sql
-- 1. Register sources of interest.
SELECT tfp_mot.register_table('public.table_a');
SELECT tfp_mot.register_table('public.table_b');

-- 2. Let predictor update heat in shared memory, then drive tfp_mot.
SELECT tfp_mot.tick();

-- 3. Query outcomes.
SELECT source_oid, mirror_oid, state FROM tfp_mot.mirror_list();
```

### C++ API (for in-process extensions)

Extensions running inside the same backend can access the singleton
engine and its sub-components:

```cpp
#include "timeflux_mot_engine.hpp"
#include "timeflux_mot_mirror_manager.hpp"

using namespace timeflux::mot;

MotEngine::instance().ensure_attached();
MirrorManager* mm = MotEngine::instance().mirror_manager();
mm->register_source(source_oid, source_name);
```

Key components exposed through `MotEngine`:

| Component | Responsibility | Typical caller |
|-----------|---------------|--------------|
| `TableRegistry` | In-memory mirror catalog (source → mirror OID, state, TTL). | Scheduler, monitor UI. |
| `MirrorManager` | State machine, promote/demote/resync/repopulate. | Scheduler (via `tick()`), DDL hooks. |
| `ResourceGuard` | `would_exceed_after_promote`, `prune_to_fit`, soft-limit probe. | Scheduler, admission controller. |
| `Router` | Rewrite `QueryDesc->plannedstmt->rtable` for read routing. | `ExecutorStart_hook`. |
| `SchemaSyncer` | React to `ALTER TABLE` / `DROP TABLE`. | Event trigger / OAT_DROP hook. |

### Interaction with tfp_predictor

`tfp_mot` does **not** compute heat itself. It reads `tfp_predictor`
shared memory through `MotEngine::attach_shmem()` / `ensure_attached()`.
The predictor writes per-table heat values; `tfp_mot.tick()` pulls those
values and runs the promote/demote decision table.

If `tfp_predictor` is not loaded, `tfp_mot` falls back to a synthetic
heat value and still functions, but promotion/demotion decisions will
not reflect real workload patterns.

### Interaction with the planner and executor

- **Read routing** is transparent: `tfp_mot` installs an
  `ExecutorStart_hook` that rewrites `rte->relid` from source OID to
  mirror OID when the source is HOT and the query is a plain SELECT.
- **Write fanout** uses a BEFORE row trigger on the source table. The
  trigger calls `tfp_mot_trigger_write_mirror`, which deserializes
  `NEW`/`OLD` and issues SPI DML against the mirror.
- **Schema sync** uses an event trigger on `ddl_command_end`
  (`ALTER TABLE`) and an object-access hook on `OAT_DROP`
  (`DROP TABLE`).

## State machine

`tfp_mot` maintains one of six states per registered source:

```
UNKNOWN ──register──► COLD ──promote──► HOT
                       ▲                │
                       │               demote
                       │                ▼
                    COOLDOWN ◄──────────┘
                       ▲
                       │ RESYNC (ALTER TABLE)
                       │
                      HOT ──schema drift──► RESYNC

HOT + mirror empty + source non-empty ──► REPOPULATE ──► HOT
```

- `UNKNOWN` — not yet registered.
- `COLD` — registered but no mirror exists.
- `HOT` — mirror exists and is considered valid for reads.
- `RESYNC` — mirror schema is being rebuilt after `ALTER TABLE`.
- `COOLDOWN` — a backend operation failed; the source is skipped for a
  cooldown period.
- `REPOPULATE` — a HOT mirror was found empty after MOT restart and is
  being refilled from the source.

## GUCs relevant to integration

A few GUCs are especially important when wiring `tfp_mot` into a larger
system:

| GUC | Default | Meaning |
|-----|---------|---------|
| `timeflux_mot.enabled` | `on` | Master switch. When `off`, all SQL APIs return no-ops. |
| `timeflux_mot.dry_run` | `off` | When `on`, decisions are logged but no mirror is actually created or dropped. |
| `timeflux_mot.resource.max_mirrors` | `32` | Hard count cap on HOT mirrors. |
| `timeflux_mot.resource.mot_soft_limit_pct` | `0.85` | Fraction of MOT memory that triggers the soft-limit gate. |
| `timeflux_mot.read_routing.enabled` | `off` | Enable the `ExecutorStart_hook` rewrite. |
| `timeflux_mot.write_fanout.enabled` | `on` | Enable BEFORE-row triggers on source tables. |
| `timeflux_mot.schema_sync.enabled` | `on` | Enable `ALTER TABLE`/`DROP TABLE` hooks. |

Read the full list with current values:

```sql
SELECT * FROM tfp_mot.guc_show();
```

## Troubleshooting

| Symptom | Likely cause | Check |
|---------|--------------|-------|
| `register_table` returns `f` | Engine is `OFF` or `WIRING_LOST`; MOT not enabled; source table uses incompatible types. | `SELECT * FROM tfp_mot.status();` |
| `CREATE FOREIGN TABLE` fails with `invalid option "mot_mirror_source"` | Kernel patch not applied. | Run `patches/mot-fdw-allow-mot-mirror-source.sh apply` from openGauss-server root and rebuild. |
| `tick()` returns 0 | No sources registered, or `timeflux_mot.enabled = off`. | `SELECT * FROM tfp_mot.mirror_list();` |
| Reads do not use the mirror | Read routing is off, source is not HOT, or query is not a plain SELECT. | `EXPLAIN (VERBOSE) SELECT ...` |
| Mirror is empty after restart | Expected for MOT; run `tfp_mot.tick()` to enter `REPOPULATE` and refill. | `SELECT * FROM tfp_mot.action_log(0);` |
| Soft-limit gate fires too early | `max_mot_global_memory` fraction differs from the hard-coded 0.80. | Adjust `timeflux_mot.resource.mot_soft_limit_pct`. |

## Project layout

```
contrib/TimeFluxPlus/mot/
├── Makefile                  — build tfp_mot.so
├── tfp_mot.control           — extension control file
├── sql/tfp_mot--1.0.sql      — extension SQL
├── License                   — Mulan PSL v2 license text
├── include/                  — pure C++ public headers
├── src/                      — pure C++ + openGauss SPI implementation
├── test/                     — unit + integration tests
└── README.md / README.zh-CN.md — this file and its Chinese translation
```

## How to build and run

```bash
# Required environment variables.
export PGDATA=/home/omm/openGauss/data_mot
export TFP_SRC=/home/omm/openGauss/openGauss-server/contrib/TimeFluxPlus/mot
export TFP_BUILD="$TFP_SRC"   # in-tree build

# Install only: build, start, load extensions (server stays running).
bash "$TFP_SRC/harness/install.sh"

# Or run the full verification pipeline (install + tests + stop).
bash "$TFP_SRC/harness/init.sh"
```

For a fresh MOT-enabled data directory:

```bash
export PGDATA=/home/omm/openGauss/data_mot
bash "$TFP_SRC/harness/setup-fresh-pgdata.sh"
# Then install tfp_mot:
bash "$TFP_SRC/harness/install.sh"
```

## License

`tfp_mot` is licensed under the Mulan Permissive Software License, Version 2
(Mulan PSL v2), the same license as the parent openGauss project. See the
[`License`](License) file for the full bilingual text.
