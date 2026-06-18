// test/integration/test_fdw_noop.cpp
// F016 regression test for the stub-FDW NULL-callbacks bug.
//
// Background: F016's stub tfp_mot_fdw.cpp (the test-env replacement for
// the missing mot_fdw) was returning a zeroed FdwRoutine* (all callbacks
// NULL). The planner's set_foreign_size would then NULL-deref at
// gausskernel/optimizer/path/allpaths.cpp:1494 when test_write_fanout
// issued `SELECT count(*) FROM public.<mirror>`. The crash signature
// showed up as a postmaster segfault with RIP=0x0.
//
// Fix (commit 3aba8a5): the stub now populates GetForeignRelSize and
// GetForeignPaths with ereport(ERROR) callbacks. Any actual query
// against a mirror now returns a clean SQL error rather than crashing
// the postmaster.
//
// This test asserts the regression doesn't recur: a SELECT against a
// tfp_mot_fdw-backed mirror must return a SQL error (with our specific
// error message), not crash. If this test ever segfaults, the stub
// has regressed.
//
// The test is libpq-based; it connects, sets up a mirror source, runs
// the SELECT, and checks the result is the expected error.
#include "libpq-fe.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

static int g_passed = 0;
static int g_failed = 0;

#define CHECK(expr)                                                        \
    do {                                                                   \
        if (expr) { ++g_passed; }                                          \
        else {                                                             \
            ++g_failed;                                                    \
            std::fprintf(stderr, "FAIL %s:%d  %s\n", __FILE__, __LINE__,   \
                         #expr);                                           \
        }                                                                  } while (0)

int main() {
    PGconn* c = PQconnectdb("");
    if (c == nullptr || PQstatus(c) != CONNECTION_OK) {
        if (c) PQfinish(c);
        std::fprintf(stderr,
                     "test_fdw_noop: cannot reach server, skipping\n");
        return 77;
    }

    // F023: detect whether mot_server is backed by the stub
    // tfp_mot_fdw (test env) or the real mot_fdw (ENABLE_MOT=1
    // production). The test asserts different behavior in each case.
    PGresult* env_r = PQexec(c,
        "SELECT w.fdwname "
        "FROM pg_foreign_server s "
        "JOIN pg_foreign_data_wrapper w ON s.srvfdw = w.oid "
        "WHERE s.srvname = 'mot_server';");
    bool is_stub = true;  // default to stub if lookup fails
    if (PQresultStatus(env_r) == PGRES_TUPLES_OK && PQntuples(env_r) == 1) {
        const char* fdwname = PQgetvalue(env_r, 0, 0);
        is_stub = (std::strcmp(fdwname, "tfp_mot_fdw") == 0);
        std::fprintf(stderr, "mot_server backed by: %s (is_stub=%d)\n",
                     fdwname, (int)is_stub);
    } else {
        std::fprintf(stderr,
            "test_fdw_noop: cannot detect mot_server FDW, assuming stub\n");
    }
    PQclear(env_r);

    // Setup: create a source + mirror.
    // F023: real mot_fdw rejects `text` columns (size -1 > 2052). Use
    // varchar(100) so this test works against both the stub and the
    // real MOT FDW.
    PGresult* r;
    r = PQexec(c, "DROP FOREIGN TABLE IF EXISTS public.fdw_noop_mirror CASCADE;");
    PQclear(r);
    r = PQexec(c, "DROP TABLE IF EXISTS public.fdw_noop_src CASCADE;");
    PQclear(r);
    r = PQexec(c, "CREATE TABLE public.fdw_noop_src (id integer PRIMARY KEY, val varchar(100));");
    PQclear(r);
    r = PQexec(c, "SELECT tfp_mot.register_table('public.fdw_noop_src'::regclass);");
    PQclear(r);
    r = PQexec(c, "SELECT tfp_mot.tick();");
    PQclear(r);

    // The actual regression assertion: SELECT count(*) against the
    // mirror must return a SQL error in stub env (NOOP callback) and
    // return 0 rows in real MOT env (mirror is freshly created).
    // If the stub regresses to NULL callbacks, the postmaster
    // segfaults and this PQexec would never return.
    r = PQexec(c, "SELECT count(*)::int FROM public.fdw_noop_src__mot_mirror;");
    ExecStatusType st = PQresultStatus(r);
    std::fprintf(stderr, "FDW SELECT result status: %d\n", (int)st);
    if (is_stub) {
        CHECK(st == PGRES_FATAL_ERROR);
        if (st == PGRES_FATAL_ERROR) {
            const char* msg = PQresultErrorMessage(r);
            std::fprintf(stderr, "  error message: %s", msg);
            CHECK(strstr(msg, "test stub") != nullptr);
        }
    } else {
        CHECK(st == PGRES_TUPLES_OK);
        if (st == PGRES_TUPLES_OK) {
            const char* val = PQgetvalue(r, 0, 0);
            std::fprintf(stderr, "  real MOT mirror row count: %s\n", val);
            CHECK(std::strcmp(val, "0") == 0);
        }
    }
    PQclear(r);

    // Cleanup.
    r = PQexec(c, "SELECT tfp_mot.unregister_table('public.fdw_noop_src'::regclass);");
    PQclear(r);
    r = PQexec(c, "DROP FOREIGN TABLE IF EXISTS public.fdw_noop_src__mot_mirror CASCADE;");
    PQclear(r);
    r = PQexec(c, "DROP TABLE IF EXISTS public.fdw_noop_src CASCADE;");
    PQclear(r);
    PQfinish(c);

    std::fprintf(stderr, "test_fdw_noop: %d passed, %d failed\n",
                 g_passed, g_failed);
    return (g_failed == 0) ? 0 : 1;
}
