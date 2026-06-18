// test/integration/test_trigger_register.cpp
// F008 integration test. Verifies the M2 §M2 阶段集成测试门限 half
// covered by F008:
//
//   R0.  tfp_mot.register_table(source) installs a pg_trigger row
//        named 'tfp_mot_mirror_write_<oid>' on the source table.
//   R1.  Repeating tfp_mot.register_table(source) is a no-op: the
//        pg_trigger row count stays at exactly 1.
//   R2.  INSERT 5 rows + UPDATE 2 rows + DELETE 1 row on the source
//        succeeds with no errors (the F008 trigger body is a stub —
//        F009 will verify mirror-side DML).
//   R3.  tfp_mot.unregister_table(source) drops the pg_trigger row.
//   R4.  timeflux_mot.write_fanout.enabled = off → INSERTs succeed
//        even when the trigger body would otherwise fail.
//
//   F009's test_write_fanout.cpp will add the mirror-DML verifications
//   that F008 deliberately doesn't make (its trigger body is a stub).
#include "libpq-fe.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

static int g_passed = 0;
static int g_failed = 0;

#define CHECK(expr)                                                       \
    do {                                                                  \
        if (expr) { ++g_passed; }                                         \
        else {                                                            \
            ++g_failed;                                                   \
            std::fprintf(stderr, "FAIL %s:%d  %s\n", __FILE__, __LINE__,  \
                         #expr);                                          \
        }                                                                 \
    } while (0)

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

// ---- R0: register_table installs the trigger ------------------------
static void test_r0_register_installs_trigger(PGconn* c) {
    exec_cmd(c, "DROP FOREIGN TABLE IF EXISTS public.tw1__mot_mirror;");
    exec_cmd(c, "DROP TABLE IF EXISTS public.tw1;");
    exec_cmd(c, "CREATE TABLE public.tw1 (id integer PRIMARY KEY, val varchar(100));");
    exec_cmd(c, "SELECT tfp_mot.register_table('public.tw1'::regclass);");

    int n = query_int(c,
        "SELECT count(*)::int FROM pg_trigger "
        " WHERE tgname LIKE 'tfp_mot_mirror_write_%' "
        "   AND tgrelid = 'public.tw1'::regclass "
        "   AND NOT tgisinternal;");
    std::fprintf(stderr, "R0 pg_trigger rows for tw1: %d (expect 1)\n", n);
    CHECK(n == 1);
}

// ---- R1: re-register is idempotent ----------------------------------
static void test_r1_re_register_is_idempotent(PGconn* c) {
    exec_cmd(c, "SELECT tfp_mot.register_table('public.tw1'::regclass);");
    int n = query_int(c,
        "SELECT count(*)::int FROM pg_trigger "
        " WHERE tgname LIKE 'tfp_mot_mirror_write_%' "
        "   AND tgrelid = 'public.tw1'::regclass "
        "   AND NOT tgisinternal;");
    std::fprintf(stderr, "R1 pg_trigger rows after re-register: %d (expect 1)\n", n);
    CHECK(n == 1);
}

// ---- R2: DML on the source does not fail ----------------------------
static void test_r2_dml_succeeds_with_trigger_active(PGconn* c) {
    // tick() promotes tw1 to HOT so the trigger has a real mirror to look
    // up. Even in F008's stub body, has_mirror() returning true makes the
    // trigger return mirror_of(); has_mirror() returning false makes it
    // return 0. Either way the main transaction must succeed.
    exec_cmd(c, "SELECT tfp_mot.tick();");
    exec_cmd(c, "INSERT INTO public.tw1 (id, val) VALUES (1,'a'),(2,'b'),(3,'c'),(4,'d'),(5,'e');");
    int n_after_insert = query_int(c,
        "SELECT count(*)::int FROM public.tw1;");
    CHECK(n_after_insert == 5);

    exec_cmd(c, "UPDATE public.tw1 SET val = val || 'x' WHERE id IN (1,2);");
    int n_with_x = query_int(c,
        "SELECT count(*)::int FROM public.tw1 WHERE val LIKE '%x';");
    CHECK(n_with_x == 2);

    exec_cmd(c, "DELETE FROM public.tw1 WHERE id = 5;");
    int n_after_delete = query_int(c,
        "SELECT count(*)::int FROM public.tw1;");
    CHECK(n_after_delete == 4);
}

// ---- R3: unregister drops the trigger -------------------------------
static void test_r3_unregister_drops_trigger(PGconn* c) {
    exec_cmd(c, "SELECT tfp_mot.unregister_table('public.tw1'::regclass);");
    int n = query_int(c,
        "SELECT count(*)::int FROM pg_trigger "
        " WHERE tgname LIKE 'tfp_mot_mirror_write_%' "
        "   AND tgrelid = 'public.tw1'::regclass "
        "   AND NOT tgisinternal;");
    std::fprintf(stderr, "R3 pg_trigger rows after unregister: %d (expect 0)\n", n);
    CHECK(n == 0);
}

// ---- R4: write_fanout=off bypasses the C entry ----------------------
static void test_r4_write_fanout_off_short_circuits(PGconn* c) {
    exec_cmd(c, "DROP FOREIGN TABLE IF EXISTS public.tw2__mot_mirror;");
    exec_cmd(c, "DROP TABLE IF EXISTS public.tw2;");
    exec_cmd(c, "CREATE TABLE public.tw2 (id integer PRIMARY KEY);");
    exec_cmd(c, "SELECT tfp_mot.register_table('public.tw2'::regclass);");
    exec_cmd(c, "SELECT tfp_mot.tick();");
    exec_cmd(c, "SET timeflux_mot.write_fanout.enabled = 'off';");
    // The PL/pgSQL wrapper's switch returns early before calling the C
    // entry. INSERTs must succeed regardless of mirror state.
    exec_cmd(c, "INSERT INTO public.tw2 (id) VALUES (10),(20),(30);");
    int n = query_int(c, "SELECT count(*)::int FROM public.tw2;");
    CHECK(n == 3);
    exec_cmd(c, "RESET timeflux_mot.write_fanout.enabled;");
}

int main() {
    PGconn* c = PQconnectdb("");
    if (c == nullptr || PQstatus(c) != CONNECTION_OK) {
        if (c) PQfinish(c);
        std::fprintf(stderr,
                     "test_trigger_register: cannot reach server, "
                     "skipping (run via harness/init.sh)\n");
        return 77;
    }

    test_r0_register_installs_trigger(c);
    test_r1_re_register_is_idempotent(c);
    test_r2_dml_succeeds_with_trigger_active(c);
    test_r3_unregister_drops_trigger(c);
    test_r4_write_fanout_off_short_circuits(c);

    // Cleanup.
    exec_cmd(c, "SELECT tfp_mot.unregister_table('public.tw2'::regclass);");
    exec_cmd(c, "DROP FOREIGN TABLE IF EXISTS public.tw1__mot_mirror;");
    exec_cmd(c, "DROP FOREIGN TABLE IF EXISTS public.tw2__mot_mirror;");
    exec_cmd(c, "DROP TABLE IF EXISTS public.tw1;");
    exec_cmd(c, "DROP TABLE IF EXISTS public.tw2;");

    PQfinish(c);
    std::printf("test_trigger_register (F008): %d passed, %d failed\n",
                g_passed, g_failed);
    return g_failed == 0 ? 0 : 1;
}
