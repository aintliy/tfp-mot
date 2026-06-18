// test/unit/test_fake_backend.cpp
// F005 unit tests for FakeMirrorBackend.
//
// Coverage:
//   - construction (no-arg)
//   - create_mirror happy path: returns distinct mirror OIDs,
//     has_mirror() flips true, create_count() ticks, last_mirror_oid()
//     updates
//   - drop_mirror happy path: has_mirror() flips false, drop_count()
//     ticks; idempotent on missing OID
//   - resync_mirror happy path: returns the new mirror OID, allocates a
//     NEW mirror OID (the old one is dropped), resync_count() ticks
//   - get_source_columns: returns the seeded columns; returns empty
//     for unknown source
//
// Failure-injection coverage lives in Task 4.
//
// Bare g++; no postgres.h. Matches the CHECK macro + g_passed/g_failed
// pattern from test_engine.cpp.
#include "fake_mirror_backend.hpp"

#include <cstdio>
#include <cstring>

using namespace timeflux::mot;
using namespace timeflux::mot::test;

static int g_passed = 0;
static int g_failed = 0;

#define CHECK(expr)                                                        \
    do {                                                                   \
        if (expr) { ++g_passed; }                                          \
        else {                                                             \
            ++g_failed;                                                    \
            std::fprintf(stderr, "FAIL %s:%d  %s\n", __FILE__, __LINE__,   \
                         #expr);                                           \
        }                                                                  \
    } while (0)

// Helper: build a ColumnDef in one expression. Tests use this to seed
// the fake's schema without manually memcpy'ing the name field.
static ColumnDef mkcol(const char* name, oid_t type_oid, int32_t typmod,
                       bool not_null) {
    ColumnDef c{};
    std::strncpy(c.name, name, sizeof(c.name) - 1);
    c.name[sizeof(c.name) - 1] = '\0';
    c.type_oid = type_oid;
    c.typmod   = typmod;
    c.not_null = not_null;
    return c;
}

// ---- Construction -------------------------------------------------------

static void test_constructs_without_args() {
    FakeMirrorBackend fb;
    CHECK(fb.create_count() == 0);
    CHECK(fb.drop_count()   == 0);
    CHECK(fb.resync_count() == 0);
    CHECK(fb.last_mirror_oid() == 0);
    CHECK(!fb.has_mirror(12345));
}

// ---- get_source_columns ------------------------------------------------

static void test_get_source_columns_unknown_returns_empty() {
    FakeMirrorBackend fb;
    auto cols = fb.get_source_columns(999);
    CHECK(cols.empty());
}

static void test_get_source_columns_returns_seeded_schema() {
    FakeMirrorBackend fb;
    fb.set_source_columns(42, {
        mkcol("id",   23 /* INT4OID */, -1, true),
        mkcol("name", 25 /* TEXTOID */, -1, false),
    });
    auto cols = fb.get_source_columns(42);
    CHECK(cols.size() == 2);
    CHECK(std::strcmp(cols[0].name, "id") == 0);
    CHECK(cols[0].type_oid == 23);
    CHECK(cols[0].not_null == true);
    CHECK(std::strcmp(cols[1].name, "name") == 0);
    CHECK(cols[1].type_oid == 25);
    CHECK(cols[1].not_null == false);
}

static void test_get_source_columns_isolates_per_source() {
    FakeMirrorBackend fb;
    fb.set_source_columns(42, {mkcol("a", 23, -1, false)});
    fb.set_source_columns(43, {mkcol("x", 23, -1, false),
                               mkcol("y", 23, -1, false)});
    CHECK(fb.get_source_columns(42).size() == 1);
    CHECK(fb.get_source_columns(43).size() == 2);
    CHECK(fb.get_source_columns(44).empty());
}

// ---- create_mirror happy path ------------------------------------------

static void test_create_mirror_returns_new_oid() {
    FakeMirrorBackend fb;
    oid_t m = fb.create_mirror(42, "public.t__mot_mirror", "mot_server");
    CHECK(m != 0);
    CHECK(fb.last_mirror_oid() == m);
    CHECK(fb.has_mirror(m));
    CHECK(fb.create_count() == 1);
}

static void test_create_mirror_allocates_distinct_oids() {
    FakeMirrorBackend fb;
    oid_t m1 = fb.create_mirror(42, "public.t1__mot_mirror", "mot_server");
    oid_t m2 = fb.create_mirror(43, "public.t2__mot_mirror", "mot_server");
    oid_t m3 = fb.create_mirror(44, "public.t3__mot_mirror", "mot_server");
    CHECK(m1 != m2);
    CHECK(m2 != m3);
    CHECK(m1 != m3);
    CHECK(fb.create_count() == 3);
    CHECK(fb.has_mirror(m1));
    CHECK(fb.has_mirror(m2));
    CHECK(fb.has_mirror(m3));
}

// ---- drop_mirror happy path --------------------------------------------

static void test_drop_mirror_removes_entry() {
    FakeMirrorBackend fb;
    oid_t m = fb.create_mirror(42, "public.t__mot_mirror", "mot_server");
    CHECK(fb.has_mirror(m));
    fb.drop_mirror(m);
    CHECK(!fb.has_mirror(m));
    CHECK(fb.drop_count() == 1);
}

static void test_drop_mirror_unknown_oid_is_idempotent() {
    // SPI's DROP FOREIGN TABLE IF EXISTS semantics — a missing mirror
    // must not raise. The fake mirrors that contract.
    FakeMirrorBackend fb;
    fb.drop_mirror(99999);   // never created
    CHECK(fb.drop_count() == 1);
    CHECK(!fb.has_mirror(99999));
}

// ---- resync_mirror happy path ------------------------------------------

static void test_resync_mirror_succeeds_and_drops_old() {
    FakeMirrorBackend fb;
    oid_t old_m = fb.create_mirror(42, "public.t__mot_mirror", "mot_server");
    CHECK(fb.has_mirror(old_m));

    oid_t new_m = fb.resync_mirror(42, old_m);
    CHECK(new_m != 0);
    CHECK(fb.resync_count() == 1);
    CHECK(!fb.has_mirror(old_m));     // old mirror gone
    CHECK(fb.has_mirror(fb.last_mirror_oid()));   // new mirror present
    CHECK(fb.last_mirror_oid() != old_m);         // distinct OID
    CHECK(new_m == fb.last_mirror_oid());
}

// ---- create_mirror failure injection -----------------------------------

static void test_create_mirror_throws_on_injected_failure() {
    FakeMirrorBackend fb;
    // ERRCODE_FDW_ERROR is 'HV000' == 0x0HV000 in PG5/openGauss; we
    // don't pin a specific magic number here — any non-zero sqlstate
    // is what the contract requires.
    fb.inject_create_failure(/*sqlstate=*/1, "synthetic fdw error");

    bool threw = false;
    try {
        fb.create_mirror(42, "public.t__mot_mirror", "mot_server");
    } catch (const MirrorBackendError& err) {
        threw = true;
        CHECK(err.sqlstate == 1);
        CHECK(std::strcmp(err.msg, "synthetic fdw error") == 0);
    }
    CHECK(threw);
    CHECK(fb.create_count() == 1);    // counted even though it threw
    CHECK(fb.last_mirror_oid() == 0);  // throw happened before OID allocation
}

static void test_create_mirror_recovers_after_one_shot_failure() {
    FakeMirrorBackend fb;
    fb.inject_create_failure(2, "transient");

    bool threw = false;
    try { fb.create_mirror(42, "public.t__mot_mirror", "mot_server"); }
    catch (const MirrorBackendError&) { threw = true; }
    CHECK(threw);

    // Next call without re-injection should succeed (one-shot semantics).
    oid_t m = fb.create_mirror(42, "public.t__mot_mirror", "mot_server");
    CHECK(m != 0);
    CHECK(fb.has_mirror(m));
    CHECK(fb.create_count() == 2);
}

// ---- drop_mirror failure injection -------------------------------------

static void test_drop_mirror_throws_on_injected_failure() {
    FakeMirrorBackend fb;
    oid_t m = fb.create_mirror(42, "public.t__mot_mirror", "mot_server");
    fb.inject_drop_failure(3, "drop denied");

    bool threw = false;
    try { fb.drop_mirror(m); }
    catch (const MirrorBackendError& err) {
        threw = true;
        CHECK(err.sqlstate == 3);
        CHECK(std::strcmp(err.msg, "drop denied") == 0);
    }
    CHECK(threw);
    CHECK(fb.drop_count() == 1);
    CHECK(fb.has_mirror(m));   // mirror NOT removed (drop failed)
}

// ---- resync_mirror failure injection -----------------------------------

static void test_resync_mirror_returns_zero_on_injected_failure() {
    FakeMirrorBackend fb;
    oid_t old_m = fb.create_mirror(42, "public.t__mot_mirror", "mot_server");
    fb.inject_resync_failure(4);

    oid_t new_m = fb.resync_mirror(42, old_m);
    CHECK(new_m == 0);
    CHECK(fb.resync_count() == 1);
    CHECK(fb.resync_fail_sqlstate() == 4);
}

static void test_resync_mirror_failure_keeps_old_mirror() {
    // Contract: resync that fails MUST leave the old mirror intact so
    // the state machine can mark COOLDOWN without losing the existing
    // HOT entry.
    FakeMirrorBackend fb;
    oid_t old_m = fb.create_mirror(42, "public.t__mot_mirror", "mot_server");
    fb.inject_resync_failure(5);

    oid_t new_m = fb.resync_mirror(42, old_m);
    CHECK(new_m == 0);
    CHECK(fb.has_mirror(old_m));
}

// ---- clear_failures ----------------------------------------------------

static void test_clear_failures_resets_all_injections() {
    FakeMirrorBackend fb;
    fb.inject_create_failure(1, "x");
    fb.inject_drop_failure(2, "y");
    fb.inject_resync_failure(3);
    fb.clear_failures();
    // All three channels must be reset to 0 (not just resync).
    CHECK(fb.resync_fail_sqlstate() == 0);
    CHECK(fb.create_fail_sqlstate() == 0);
    CHECK(fb.drop_fail_sqlstate()   == 0);

    // create/drop one-shot consumed by clear_failures too — next call succeeds.
    oid_t m = fb.create_mirror(42, "public.t__mot_mirror", "mot_server");
    CHECK(m != 0);
    fb.drop_mirror(m);   // does not throw
    CHECK(!fb.has_mirror(m));
}

int main() {
    test_constructs_without_args();

    test_get_source_columns_unknown_returns_empty();
    test_get_source_columns_returns_seeded_schema();
    test_get_source_columns_isolates_per_source();

    test_create_mirror_returns_new_oid();
    test_create_mirror_allocates_distinct_oids();

    test_drop_mirror_removes_entry();
    test_drop_mirror_unknown_oid_is_idempotent();

    test_resync_mirror_succeeds_and_drops_old();

    test_create_mirror_throws_on_injected_failure();
    test_create_mirror_recovers_after_one_shot_failure();

    test_drop_mirror_throws_on_injected_failure();

    test_resync_mirror_returns_zero_on_injected_failure();
    test_resync_mirror_failure_keeps_old_mirror();

    test_clear_failures_resets_all_injections();

    std::printf("FakeBackend: %d passed, %d failed\n", g_passed, g_failed);
    return g_failed == 0 ? 0 : 1;
}
