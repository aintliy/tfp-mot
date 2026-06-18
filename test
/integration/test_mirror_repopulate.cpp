// test/integration/test_mirror_repopulate.cpp
// F018 integration test. Verifies the post-MOT-restart recovery path:
//   1. Register a source, tick, mirror has 100 rows.
//   2. Manually TRUNCATE the mirror to simulate an MOT restart that
//      wiped the in-memory data while leaving the foreign-table
//      metadata intact.
//   3. tick() must enter REPOPULATE, batched-INSERT from source,
//      and transition back to HOT.
//   4. Verify mirror has 100 rows; verify action_log has a REPOPULATE
//      entry; verify the next tick does NOT re-enter REPOPULATE.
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

static void exec_cmd(PGconn* c, const char* sql) {
    PGresult* r = PQexec(c, sql);
    ExecStatusType st = PQresultStatus(r);
    if (st != PGRES_COMMAND_OK && st != PGRES_TUPLES_OK) {
        std::fprintf(stderr, "exec failed: %s\n  sql=%s\n",
                     PQresultErrorMessage(r), sql);
        ++g_failed;
    }
    PQclear(r);
}

static int query_int(PGconn* c, const char* sql) {
    PGresult* r = PQexec(c, sql);
    int n = -1;
    if (PQresultStatus(r) == PGRES_TUPLES_OK && PQntuples(r) > 0) {
        n = std::atoi(PQgetvalue(r, 0, 0));
    } else {
        std::fprintf(stderr, "query_int failed: %s\n  sql=%s\n",
                     PQresultErrorMessage(r), sql);
    }
    PQclear(r);
    return n;
}

// ---- T0: setup — source with 100 rows, register, tick, mirror has 100 ---
//
// F018 design: decide() transitions COLD → HOT (creates FDW table only,
// no row copy) → REPOPULATE (SPI batched INSERT from source) on the
// NEXT tick when the new mirror is detected empty. So T0 needs TWO
// ticks: first tick does PROMOTE (empty mirror), second tick does
// REPOPULATE → HOT with rows.
static void test_t0_setup(PGconn* c) {
    exec_cmd(c, "DROP FOREIGN TABLE IF EXISTS public.rep_src__mot_mirror;");
    exec_cmd(c, "DROP TABLE IF EXISTS public.rep_src CASCADE;");
    exec_cmd(c, "CREATE TABLE public.rep_src ("
                "  id integer PRIMARY KEY, val varchar(50));");
    exec_cmd(c, "INSERT INTO public.rep_src "
                "  SELECT g, 'v' || g FROM generate_series(1, 100) g;");
    exec_cmd(c, "SELECT tfp_mot.register_table('public.rep_src'::regclass);");
    // First tick: PROMOTE (COLD → HOT, mirror created with 0 rows).
    exec_cmd(c, "SELECT tfp_mot.tick();");
    // Second tick: REPOPULATE (HOT w/ 0 rows → SPI batched INSERT → HOT).
    exec_cmd(c, "SELECT tfp_mot.tick();");
    int n = query_int(c, "SELECT count(*)::int FROM public.rep_src__mot_mirror;");
    std::fprintf(stderr, "T0 mirror row count after setup: %d (expect 100)\n", n);
    CHECK(n == 100);
}

// ---- T1: simulate MOT restart by TRUNCATE the mirror -------------------
static void test_t1_truncate_mirror(PGconn* c) {
    exec_cmd(c, "TRUNCATE public.rep_src__mot_mirror;");
    int n = query_int(c, "SELECT count(*)::int FROM public.rep_src__mot_mirror;");
    std::fprintf(stderr, "T1 mirror row count after TRUNCATE: %d (expect 0)\n", n);
    CHECK(n == 0);
}

// ---- T2: tick triggers REPOPULATE; mirror has 100 rows again -----------
static void test_t2_tick_repopulates(PGconn* c) {
    int repopulate_before = query_int(c,
        "SELECT count(*)::int FROM tfp_mot.action_log(0) "
        " WHERE action = 'REPOPULATE';");
    exec_cmd(c, "SELECT tfp_mot.tick();");
    int n = query_int(c, "SELECT count(*)::int FROM public.rep_src__mot_mirror;");
    int repopulate_after = query_int(c,
        "SELECT count(*)::int FROM tfp_mot.action_log(0) "
        " WHERE action = 'REPOPULATE';");
    std::fprintf(stderr, "T2 mirror row count: %d (expect 100); REPOPULATE log "
                         "entries: before=%d after=%d (expect after>before)\n",
                 n, repopulate_before, repopulate_after);
    CHECK(n == 100);
    CHECK(repopulate_after > repopulate_before);
}

// ---- T3: second tick does NOT re-enter REPOPULATE ----------------------
static void test_t3_no_double_repopulate(PGconn* c) {
    int repopulate_before = query_int(c,
        "SELECT count(*)::int FROM tfp_mot.action_log(0) "
        " WHERE action = 'REPOPULATE';");
    exec_cmd(c, "SELECT tfp_mot.tick();");
    int repopulate_after = query_int(c,
        "SELECT count(*)::int FROM tfp_mot.action_log(0) "
        " WHERE action = 'REPOPULATE';");
    std::fprintf(stderr, "T3 REPOPULATE log entries: before=%d after=%d (expect equal; "
                         "no second repopulate)\n",
                 repopulate_before, repopulate_after);
    CHECK(repopulate_after == repopulate_before);
}

int main() {
    PGconn* c = PQconnectdb("");
    if (c == nullptr || PQstatus(c) != CONNECTION_OK) {
        if (c) PQfinish(c);
        std::fprintf(stderr,
                     "test_mirror_repopulate: cannot reach server, "
                     "skipping (run via harness/init.sh)\n");
        return 77;
    }

    test_t0_setup(c);
    test_t1_truncate_mirror(c);
    test_t2_tick_repopulates(c);
    test_t3_no_double_repopulate(c);

    // Cleanup.
    exec_cmd(c, "SELECT tfp_mot.unregister_table('public.rep_src'::regclass);");
    exec_cmd(c, "DROP FOREIGN TABLE IF EXISTS public.rep_src__mot_mirror;");
    exec_cmd(c, "DROP TABLE IF EXISTS public.rep_src CASCADE;");

    PQfinish(c);
    std::printf("test_mirror_repopulate (F018): %d passed, %d failed\n",
                g_passed, g_failed);
    return g_failed == 0 ? 0 : 1;
}