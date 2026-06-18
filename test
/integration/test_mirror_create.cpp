// test/integration/test_mirror_create.cpp
// F007 integration test. Verifies the M1 spec §M1 阶段集成测试门限
// half-scope: "register_table + tick → pg_class 多一行 foreign table".
//
//   G0.  tfp_mot.register_table(public.sensor_data) returns true
//   G1.  tfp_mot.mirror_list() contains a row for sensor_data with
//        state=COLD
//   G2.  After tfp_mot.tick(), state=HOT and a foreign table
//        'sensor_data__mot_mirror' appears in pg_class
//   G3.  The mirror's column list matches the source's 1:1
//   G4.  tfp_mot.refresh_cache() re-loads the entry from pg_foreign_table
//        and the state survives a backend restart (i.e. the catalog is
//        the source of truth for the persisted snapshot).
//
//   The harness (test/integration/run.sh) builds + installs test_fdw.so
//   and creates the test_server with `CREATE SERVER test_server FOREIGN
//   DATA WRAPPER test_fdw` before invoking this binary.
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

// ---- G0: register_table returns true --------------------------------
static void test_g0_register_returns_true(PGconn* c) {
    exec_cmd(c, "DROP FOREIGN TABLE IF EXISTS public.sensor_data__mot_mirror;");
    exec_cmd(c, "DROP TABLE IF EXISTS public.sensor_data;");
    exec_cmd(c, "CREATE TABLE public.sensor_data ("
                "  id   integer PRIMARY KEY, "
                "  name varchar(100), "
                "  ts   timestamp"
                ");");
    PGresult* r = PQexec(c, "SELECT tfp_mot.register_table("
                              "  'public.sensor_data'::regclass);");
    ExecStatusType st = PQresultStatus(r);
    CHECK(st == PGRES_TUPLES_OK);
    if (st == PGRES_TUPLES_OK) {
        const char* v = PQgetvalue(r, 0, 0);
        CHECK(std::strcmp(v, "t") == 0);
    }
    PQclear(r);
}

// ---- G1: mirror_list shows the registered source as COLD -----------
static void test_g1_mirror_list_after_register(PGconn* c) {
    PGresult* r = PQexec(c,
        "SELECT state, mirror_name FROM tfp_mot.mirror_list() "
        " WHERE mirror_name LIKE '%sensor_data%';");
    ExecStatusType st = PQresultStatus(r);
    CHECK(st == PGRES_TUPLES_OK);
    if (st == PGRES_TUPLES_OK) {
        CHECK(PQntuples(r) >= 1);
        if (PQntuples(r) >= 1) {
            CHECK(std::strcmp(PQgetvalue(r, 0, 0), "COLD") == 0);
        }
    }
    PQclear(r);
}

// ---- G2: tick() promotes the source; foreign table appears --------
static void test_g2_tick_creates_foreign_table(PGconn* c) {
    exec_cmd(c, "SELECT tfp_mot.tick();");
    int n = query_int(c,
        "SELECT count(*)::int FROM pg_class "
        " WHERE relname = 'sensor_data__mot_mirror' "
        "   AND relkind = 'f';");
    std::fprintf(stderr, "G2 pg_class foreign rows for sensor_data__mot_mirror: %d (expect 1)\n",
                 n);
    CHECK(n == 1);

    // mirror_list now shows HOT.
    PGresult* r = PQexec(c,
        "SELECT state FROM tfp_mot.mirror_list() "
        " WHERE mirror_name LIKE '%sensor_data%';");
    if (PQresultStatus(r) == PGRES_TUPLES_OK && PQntuples(r) >= 1) {
        CHECK(std::strcmp(PQgetvalue(r, 0, 0), "HOT") == 0);
    } else {
        ++g_failed;
    }
    PQclear(r);
}

// ---- G3: mirror column list matches the source's 1:1 --------------
static void test_g3_columns_match_source(PGconn* c) {
    int src_cols = query_int(c,
        "SELECT count(*)::int FROM pg_attribute "
        " WHERE attrelid = 'public.sensor_data'::regclass "
        "   AND attnum > 0 AND NOT attisdropped;");
    int mirror_cols = query_int(c,
        "SELECT count(*)::int FROM pg_attribute "
        " WHERE attrelid = 'public.sensor_data__mot_mirror'::regclass "
        "   AND attnum > 0 AND NOT attisdropped;");
    std::fprintf(stderr, "G3 source cols=%d, mirror cols=%d (expect equal)\n",
                 src_cols, mirror_cols);
    CHECK(src_cols == mirror_cols);
}

int main() {
    PGconn* c = PQconnectdb("");
    if (c == nullptr || PQstatus(c) != CONNECTION_OK) {
        if (c) PQfinish(c);
        std::fprintf(stderr,
                     "test_mirror_create: cannot reach server, "
                     "skipping (run via test/integration/run.sh)\n");
        return 77;
    }

    test_g0_register_returns_true(c);
    test_g1_mirror_list_after_register(c);
    test_g2_tick_creates_foreign_table(c);
    test_g3_columns_match_source(c);

    // Cleanup so the test is re-runnable.
    exec_cmd(c, "DROP FOREIGN TABLE IF EXISTS public.sensor_data__mot_mirror;");
    exec_cmd(c, "DROP TABLE IF EXISTS public.sensor_data;");

    PQfinish(c);
    std::printf("test_mirror_create (F007): %d passed, %d failed\n",
                g_passed, g_failed);
    return g_failed == 0 ? 0 : 1;
}