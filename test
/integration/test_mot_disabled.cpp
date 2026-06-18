// test/integration/test_mot_disabled.cpp
// F004 + F007: M0-era gate. Verifies the SQL surface exists
// (8 pg_proc entries), the GUC table is populated (21 rows),
// refresh_cache / tick are callable, and register_table +
// unregister_table work end-to-end (F007's real implementations;
// the F004 stub was "raise ERROR").
//
//   G0.  pg_proc contains >= 8 tfp_mot.* functions
//   G1.  tfp_mot.status() returns one of the 4 valid F007 states
//   G2.  tfp_mot.guc_show() returns 21 rows
//   G3.  tfp_mot.refresh_cache() returns 't'
//   G4.  tfp_mot.tick() returns 0 (no registered sources in this env)
//   G5.  tfp_mot.register_table + unregister_table succeed (F007)
//
// The harness (test/integration/run.sh) takes care of installing the .so,
// ensuring shared_preload_libraries, and CREATE EXTENSION tfp_mot. This
// binary just asserts. Connection params come from the environment
// (PGHOST/PGPORT/PGUSER/PGDATABASE); run.sh exports them.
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

// ---- G0: 8 functions installed -------------------------------------
static void test_g0_function_count(PGconn* c) {
    PGresult* r = PQexec(c,
        "SELECT count(*)::int FROM pg_proc p "
        "JOIN pg_namespace n ON p.pronamespace = n.oid "
        "WHERE n.nspname = 'tfp_mot';");
    CHECK(r != nullptr);
    CHECK(PQresultStatus(r) == PGRES_TUPLES_OK);
    if (PQresultStatus(r) == PGRES_TUPLES_OK) {
        int n = std::atoi(PQgetvalue(r, 0, 0));
        std::fprintf(stderr, "G0 pg_proc count for tfp_mot: %d (expect >= 8)\n", n);
        CHECK(n >= 8);
    }
    PQclear(r);
}

// ---- G1: status returns one of the 4 valid F007 states --------------
static void test_g1_status_off(PGconn* c) {
    // openGauss requires an explicit column-definition list when calling
    // a function declared as RETURNS record (even with OUT parameters);
    // the AS s(...) clause names the output column for the SELECT.
    PGresult* r = PQexec(c,
        "SELECT mot_engine_state FROM tfp_mot.status() "
        "AS s(mot_engine_state text);");
    CHECK(r != nullptr);
    CHECK(PQresultStatus(r) == PGRES_TUPLES_OK);
    if (PQresultStatus(r) == PGRES_TUPLES_OK) {
        CHECK(PQntuples(r) == 1);
        const char* state = PQgetvalue(r, 0, 0);
        std::fprintf(stderr,
                     "G1 status.mot_engine_state: '%s' "
                     "(expect one of OFF / DRY_RUN / ON / WIRING_LOST)\n",
                     state);
        // F007: status() now returns the live engine state, not a
        // literal 'OFF'. Accept any of the 4 valid states.
        bool valid_state =
            (std::strcmp(state, "OFF") == 0) ||
            (std::strcmp(state, "DRY_RUN") == 0) ||
            (std::strcmp(state, "ON") == 0) ||
            (std::strcmp(state, "WIRING_LOST") == 0);
        CHECK(valid_state);
    } else {
        std::fprintf(stderr, "G1 PQresultErrorMessage: %s\n", PQresultErrorMessage(r));
    }
    PQclear(r);
}

// ---- G2: guc_show returns 21 rows ----------------------------------
static void test_g2_guc_show_21(PGconn* c) {
    PGresult* r = PQexec(c, "SELECT count(*)::int FROM tfp_mot.guc_show();");
    CHECK(r != nullptr);
    CHECK(PQresultStatus(r) == PGRES_TUPLES_OK);
    if (PQresultStatus(r) == PGRES_TUPLES_OK) {
        int n = std::atoi(PQgetvalue(r, 0, 0));
        std::fprintf(stderr, "G2 guc_show row count: %d (expect 21)\n", n);
        CHECK(n == 21);
    } else {
        std::fprintf(stderr, "G2 PQresultErrorMessage: %s\n", PQresultErrorMessage(r));
    }
    PQclear(r);
}

// ---- G3: refresh_cache returns true --------------------------------
static void test_g3_refresh_cache_true(PGconn* c) {
    PGresult* r = PQexec(c, "SELECT tfp_mot.refresh_cache();");
    CHECK(r != nullptr);
    CHECK(PQresultStatus(r) == PGRES_TUPLES_OK);
    if (PQresultStatus(r) == PGRES_TUPLES_OK) {
        const char* val = PQgetvalue(r, 0, 0);
        std::fprintf(stderr, "G3 refresh_cache: '%s' (expect 't')\n", val);
        CHECK(std::strcmp(val, "t") == 0);
    } else {
        std::fprintf(stderr, "G3 PQresultErrorMessage: %s\n", PQresultErrorMessage(r));
    }
    PQclear(r);
}

// ---- G4: tick returns 0 (stub) or >=0 (real MOT) -------------------
static void test_g4_tick_zero(PGconn* c) {
    // F023: in the stub FDW env (tfp_mot_fdw), tick() must return 0
    // because no state machine work happens. In a real ENABLE_MOT=1
    // env (mot_fdw), tick() may return >=0 if there are registered
    // tables being promoted/demoted.
    PGresult* env_r = PQexec(c,
        "SELECT w.fdwname "
        "FROM pg_foreign_server s "
        "JOIN pg_foreign_data_wrapper w ON s.srvfdw = w.oid "
        "WHERE s.srvname = 'mot_server';");
    bool is_stub = true;
    if (PQresultStatus(env_r) == PGRES_TUPLES_OK && PQntuples(env_r) == 1) {
        is_stub = (std::strcmp(PQgetvalue(env_r, 0, 0), "tfp_mot_fdw") == 0);
    }
    PQclear(env_r);

    PGresult* r = PQexec(c, "SELECT tfp_mot.tick();");
    CHECK(r != nullptr);
    CHECK(PQresultStatus(r) == PGRES_TUPLES_OK);
    if (PQresultStatus(r) == PGRES_TUPLES_OK) {
        const char* val = PQgetvalue(r, 0, 0);
        std::fprintf(stderr, "G4 tick: '%s' (is_stub=%d)\n", val, (int)is_stub);
        if (is_stub) {
            CHECK(std::strcmp(val, "0") == 0);
        } else {
            int n = std::atoi(val);
            CHECK(n >= 0);
        }
    } else {
        std::fprintf(stderr, "G4 PQresultErrorMessage: %s\n", PQresultErrorMessage(r));
    }
    PQclear(r);
}

// ---- G5: register_table + unregister_table succeed (F007) ----------
static void test_g5_register_table_errors(PGconn* c) {
    // F004 asserted that register_table raised ERROR with the
    // "tfp_mot not yet implemented (M1)" message. F007 fully
    // implemented it, so we now exercise the positive path: create
    // a real source table, register it, then unregister + drop it
    // for cleanliness.
    //
    // We don't assert on the resulting 'sensor_data__mot_mirror'
    // existence here — that's what test_mirror_create / test_mirror_drop
    // cover in detail. This is just the smoke test that the public
    // register_table / unregister_table SQL functions do not error.
    PGresult* r = nullptr;

    r = PQexec(c, "DROP FOREIGN TABLE IF EXISTS public.sensor_data__mot_mirror;");
    CHECK(r != nullptr);
    CHECK(PQresultStatus(r) == PGRES_COMMAND_OK);
    PQclear(r);

    r = PQexec(c, "DROP TABLE IF EXISTS public.sensor_data;");
    CHECK(r != nullptr);
    CHECK(PQresultStatus(r) == PGRES_COMMAND_OK);
    PQclear(r);

    r = PQexec(c, "CREATE TABLE public.sensor_data (id integer);");
    CHECK(r != nullptr);
    CHECK(PQresultStatus(r) == PGRES_COMMAND_OK);
    PQclear(r);

    r = PQexec(c,
               "SELECT tfp_mot.register_table('public.sensor_data'::regclass);");
    ExecStatusType st = PQresultStatus(r);
    std::fprintf(stderr, "G5 register_table status: %s (expect PGRES_TUPLES_OK)\n",
                 PQresStatus(st));
    CHECK(st == PGRES_TUPLES_OK);
    if (st == PGRES_TUPLES_OK) {
        const char* v = PQgetvalue(r, 0, 0);
        std::fprintf(stderr, "G5 register_table return: '%s' (expect 't')\n", v);
        CHECK(std::strcmp(v, "t") == 0);
    } else {
        std::fprintf(stderr, "G5 register_table error: %s\n",
                     PQresultErrorMessage(r));
    }
    PQclear(r);

    // Sanity: unregister_table also succeeds and returns 't'.
    r = PQexec(c,
               "SELECT tfp_mot.unregister_table('public.sensor_data'::regclass);");
    ExecStatusType stu = PQresultStatus(r);
    std::fprintf(stderr, "G5 unregister_table status: %s (expect PGRES_TUPLES_OK)\n",
                 PQresStatus(stu));
    CHECK(stu == PGRES_TUPLES_OK);
    if (stu == PGRES_TUPLES_OK) {
        const char* v = PQgetvalue(r, 0, 0);
        std::fprintf(stderr, "G5 unregister_table return: '%s' (expect 't')\n", v);
        CHECK(std::strcmp(v, "t") == 0);
    } else {
        std::fprintf(stderr, "G5 unregister_table error: %s\n",
                     PQresultErrorMessage(r));
    }
    PQclear(r);

    // Cleanup: drop the mirror the test triggered (if present) and
    // the source table. We try; failure here is informational.
    r = PQexec(c, "DROP FOREIGN TABLE IF EXISTS public.sensor_data__mot_mirror;");
    CHECK(r != nullptr);
    PQclear(r);
    r = PQexec(c, "DROP TABLE IF EXISTS public.sensor_data;");
    CHECK(r != nullptr);
    CHECK(PQresultStatus(r) == PGRES_COMMAND_OK);
    PQclear(r);
}

int main() {
    // libpq reads connection params from the environment (PGHOST,
    // PGPORT, PGUSER, PGDATABASE). The integration harness sets these
    // before invoking the binary; running this test outside the harness
    // is not supported.
    PGconn* c = PQconnectdb("");
    if (c == nullptr || PQstatus(c) != CONNECTION_OK) {
        if (c) PQfinish(c);
        std::fprintf(stderr,
                     "test_mot_disabled: cannot reach server, "
                     "skipping (run via test/integration/run.sh)\n");
        return 77;   // automake-style "skip" exit code
    }

    test_g0_function_count(c);
    test_g1_status_off(c);
    test_g2_guc_show_21(c);
    test_g3_refresh_cache_true(c);
    test_g4_tick_zero(c);
    test_g5_register_table_errors(c);

    PQfinish(c);

    std::printf("test_mot_disabled (F004): %d passed, %d failed\n",
                g_passed, g_failed);
    return g_failed == 0 ? 0 : 1;
}
