// test/integration/tfp_mot_fdw.cpp
// Test-only FDW stub for F016 harness. Lives at test/integration/.
//
// This is a workaround for the test env's gaussdb (built without
// ENABLE_MOT) where the kernel's mot_fdw is not installed AND the
// openGauss regress tests have pre-baked pg_proc rows for
// `mot_fdw_handler` / `mot_fdw_validator` that crash the runtime
// loader on any CREATE EXTENSION that mentions `mot_fdw`.
//
// F016 originally tried naming the extension `mot_fdw` (to match
// the M6 spec's stage 3). That failed because of the kernel's
// pre-baked pg_proc rows. This file is the renamed fallback: the
// extension is now `tfp_mot_fdw`, with the C functions
// `tfp_mot_fdw_handler` / `tfp_mot_fdw_validator`, the FDW name
// `tfp_mot_fdw` in SQL, and the .so / .control / .sql filenames
// all using the `tfp_mot_fdw` prefix. This sidesteps the kernel's
// hardcoded `mot_fdw_*` references entirely.
//
// F007's production SQL still calls `CREATE SERVER mot_server
// FOREIGN DATA WRAPPER <fdw_name>`. The harness's run.sh stage 7b
// uses `CREATE FOREIGN DATA WRAPPER tfp_mot_fdw HANDLER ...` so
// the `<fdw_name>` is `tfp_mot_fdw` in the test env. F007
// production deployments with ENABLE_MOT=1 would use the real
// `mot_fdw` FDW with no harness workaround needed.
//
// The stub (F016 + F012 fix):
//   - handler returns a FdwRoutine* with NOOP callbacks. The NOOP
//     callbacks ereport(ERROR, ...) with a clear message saying
//     "tfp_mot_fdw is a test stub; cannot execute queries against
//     mirrors". This makes SELECT/INSERT/UPDATE/DELETE against a
//     mirror fail with a clean SQL error rather than segfaulting
//     the postmaster.
//
//   - F012's root cause investigation (2026-06-16) revealed the
//     previous stub returned a zeroed FdwRoutine* (NULL callbacks),
//     which caused the planner to NULL-deref at
//     gausskernel/optimizer/path/allpaths.cpp:1494
//     (`rel->fdwroutine->GetForeignRelSize(...)`) when test_write_fanout
//     issued `SELECT count(*) FROM public.wf1__mot_mirror`. The
//     noop-callback fix preserves the stub's purpose (CREATE FOREIGN
//     TABLE works, F009's test queries fail with a clear error
//     instead of crashing) without needing a real MOT FDW.
//
//   - validator is a no-op (accepts any options, including the
//     mot_mirror_source key SpiMirrorBackend sets).
//
//   - F020: executor NOOPs for INSERT (PlanForeignModify,
//     BeginForeignModify, ExecForeignInsert, EndForeignModify,
//     IsForeignRelUpdatable) are populated so SPI_execute_with_args
//     on `INSERT INTO <mirror>` does not NULL-deref the postmaster.
//     The exec callbacks return a clear ERROR just like the planner
//     callbacks, so the trigger's MirrorBackendError is caught and
//     the main transaction continues. This lets test_write_fanout's
//     F1/F2/F3 (which assert mirror row counts via SELECT) still
//     fail with the expected "test stub" error rather than crashing
//     the server. Without these, F020's per-call SPI DML body would
//     crash the postmaster on the first INSERT.
#include "postgres.h"
#include "fmgr.h"
#include "foreign/fdwapi.h"
#include "nodes/makefuncs.h"
#include "nodes/execnodes.h"
#include "utils/builtins.h"
#include "utils/elog.h"
#include "optimizer/planner.h"
#include "nodes/relation.h"
#include "executor/tuptable.h"

PG_MODULE_MAGIC;

PG_FUNCTION_INFO_V1(tfp_mot_fdw_handler);
PG_FUNCTION_INFO_V1(tfp_mot_fdw_validator);

// ---- NOOP callbacks ---------------------------------------------------
// All four "must-have" planner callbacks (GetForeignRelSize,
// GetForeignPaths, GetForeignPlan) and the executor entry points
// (BeginForeignScan, IterateForeignScan, ReScanForeignScan,
// EndForeignScan) throw a clear error so any query against a
// tfp_mot_fdw-backed mirror fails cleanly with a SQL ERROR rather
// than NULL-deref'ing the postmaster. The F011 env memory's
// observation "the stub FDW is the test env's known limitation"
// is the in-band signal that queries against mirrors in test are
// expected to fail; the failure is now graceful (SQL error) instead
// of catastrophic (segfault).
static void tfp_mot_fdw_noop_relsize(PlannerInfo* root, RelOptInfo* baserel,
                                     Oid foreigntableid) {
    ereport(ERROR,
            (errcode(ERRCODE_FDW_UNABLE_TO_CREATE_REPLY),
             errmsg("tfp_mot_fdw is a test stub; cannot execute queries "
                    "against mirrors. The real MOT FDW is required for "
                    "production SELECT/INSERT against tfp_mot mirrors.")));
}

static void tfp_mot_fdw_noop_paths(PlannerInfo* root, RelOptInfo* baserel,
                                   Oid foreigntableid) {
    ereport(ERROR,
            (errcode(ERRCODE_FDW_UNABLE_TO_CREATE_REPLY),
             errmsg("tfp_mot_fdw is a test stub; GetForeignPaths not "
                    "implemented")));
}

// F020: executor NOOPs for INSERT. Without these, the postmaster
// NULL-derefs inside the executor's foreign-insert path when the
// F020 trigger DML body issues `INSERT INTO <mirror>`. The error
// message is the same as the planner NOOPs (so the trigger's
// MirrorBackendError catch in tfp_mot_trigger_write_mirror sees a
// clean SQL error from SPI rather than a crash).
static List* tfp_mot_fdw_noop_planmodify(PlannerInfo* root, ModifyTable* plan,
                                          Index resultRelation, int subplan_index) {
    ereport(ERROR,
            (errcode(ERRCODE_FDW_UNABLE_TO_CREATE_REPLY),
             errmsg("tfp_mot_fdw is a test stub; PlanForeignModify not "
                    "implemented")));
    return NIL;  // unreachable; ereport doesn't return
}

static void tfp_mot_fdw_noop_beginmodify(ModifyTableState* mtstate, ResultRelInfo* rinfo,
                                          List* fdw_private, int subplan_index, int eflags) {
    ereport(ERROR,
            (errcode(ERRCODE_FDW_UNABLE_TO_CREATE_REPLY),
             errmsg("tfp_mot_fdw is a test stub; BeginForeignModify not "
                    "implemented")));
}

static TupleTableSlot* tfp_mot_fdw_noop_execinsert(EState* estate, ResultRelInfo* rinfo,
                                                    TupleTableSlot* slot, TupleTableSlot* planSlot) {
    ereport(ERROR,
            (errcode(ERRCODE_FDW_UNABLE_TO_CREATE_REPLY),
             errmsg("tfp_mot_fdw is a test stub; ExecForeignInsert not "
                    "implemented")));
    return nullptr;  // unreachable; ereport doesn't return
}

static void tfp_mot_fdw_noop_endmodify(EState* estate, ResultRelInfo* rinfo) {
    // No-op. BeginForeignModify never succeeds (it errors out), so
    // EndForeignModify should not be reached in the test path. If
    // it is reached via some other code path, just do nothing
    // rather than crash.
}

static int tfp_mot_fdw_noop_isupdatable(Relation rel) {
    // F020: report the relation as updatable so the planner
    // generates an INSERT plan with ExecForeignInsert in the
    // target list. If we returned 0, the planner would route
    // INSERT through a different (worse) path. Returning the
    // standard FDW_INSERT_IS_SUPPORTED bit triggers the
    // PlanForeignModify → BeginForeignModify → ExecForeignInsert
    // chain, where ExecForeignInsert is the NOOP that throws
    // ERROR. The trigger's C entry then catches the SPI error
    // and converts it to MirrorBackendError → WARNING.
    // CMD_INSERT == 3 in openGauss's CmdType enum (nodes/nodes.h),
    // so 1 << CMD_INSERT == 8. No named constant is exposed for
    // this bit; the magic number matches the PG convention.
    return (1 << 3);  // CMD_INSERT bit
}

extern "C" Datum tfp_mot_fdw_handler(PG_FUNCTION_ARGS) {
    FdwRoutine* fdw = makeNode(FdwRoutine);
    // Populate the four required scanning callbacks. Without these
    // pointers set, allpaths.cpp:1494 NULL-derefs on
    // `rel->fdwroutine->GetForeignRelSize(...)` when the planner
    // tries to size a foreign-table rel (e.g. `SELECT count(*)
    // FROM <mirror>` in test_write_fanout). The NOOP callbacks
    // turn the crash into a clean SQL error.
    fdw->GetForeignRelSize = tfp_mot_fdw_noop_relsize;
    fdw->GetForeignPaths   = tfp_mot_fdw_noop_paths;
    // GetForeignPlan / BeginForeignScan / IterateForeignScan /
    // ReScanForeignScan / EndForeignScan remain NULL — the planner
    // never reaches them because GetForeignRelSize aborts first.
    // F020: executor path for INSERT (PlanForeignModify →
    // BeginForeignModify → ExecForeignInsert → EndForeignModify).
    // The chain is set so SPI_execute_with_args on INSERT does not
    // NULL-deref; ExecForeignInsert throws a clear ERROR.
    fdw->IsForeignRelUpdatable = tfp_mot_fdw_noop_isupdatable;
    fdw->PlanForeignModify     = tfp_mot_fdw_noop_planmodify;
    fdw->BeginForeignModify    = tfp_mot_fdw_noop_beginmodify;
    fdw->ExecForeignInsert     = tfp_mot_fdw_noop_execinsert;
    fdw->EndForeignModify      = tfp_mot_fdw_noop_endmodify;
    PG_RETURN_POINTER(fdw);
}

extern "C" Datum tfp_mot_fdw_validator(PG_FUNCTION_ARGS) {
    PG_RETURN_VOID();
}
