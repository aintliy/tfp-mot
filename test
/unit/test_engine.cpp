// test/unit/test_engine.cpp
// F002 unit tests:
//   - MotEngine singleton: instance() returns the same reference, accessors
//     do not throw and return non-null pointers, accessors return the same
//     pointer across calls (.get() invariant), attach_shmem() / ensure_attached()
//     are idempotent, run_tick() returns 0.
//   - TableRegistry placeholder: constructs, lookups on an empty registry
//     return nullptr / empty vector, clear() and refresh() are idempotent.
// Bare g++; no postgres.h. Links against
//   src/timeflux_mot_engine.cpp
//   src/timeflux_mot_table_registry.cpp
#include "timeflux_mot_engine.hpp"
#include "timeflux_mot_table_registry.hpp"

#include <cstdio>

using namespace timeflux::mot;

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

// ---- MotEngine singleton ----------------------------------------------

static void test_singleton_returns_same_instance() {
    MotEngine& a = MotEngine::instance();
    MotEngine& b = MotEngine::instance();
    CHECK(&a == &b);
}

static void test_run_tick_returns_zero() {
    CHECK(MotEngine::instance().run_tick() == 0);
}

static void test_run_tick_repeatable() {
    // F002 contract: run_tick() is idempotent (no state change) and
    // always returns 0 in M0.
    CHECK(MotEngine::instance().run_tick() == 0);
    CHECK(MotEngine::instance().run_tick() == 0);
}

// ---- Accessors --------------------------------------------------------

static void test_registry_accessor_non_null() {
    CHECK(MotEngine::instance().registry() != nullptr);
}

static void test_mirror_manager_accessor_non_null() {
    CHECK(MotEngine::instance().mirror_manager() != nullptr);
}

static void test_router_accessor_non_null() {
    CHECK(MotEngine::instance().router() != nullptr);
}

static void test_syncer_accessor_non_null() {
    CHECK(MotEngine::instance().syncer() != nullptr);
}

static void test_guard_accessor_non_null() {
    CHECK(MotEngine::instance().guard() != nullptr);
}

static void test_accessor_returns_same_pointer_across_calls() {
    // Pins the .get() semantics. If a future maintainer "fixes" the
    // accessor body to use .release() (per the ambiguous spec text),
    // the second call would return nullptr and this test would fail.
    TableRegistry* p1 = MotEngine::instance().registry();
    TableRegistry* p2 = MotEngine::instance().registry();
    CHECK(p1 == p2);
    CHECK(p1 != nullptr);
}

// ---- Attach lifecycle --------------------------------------------------

static void test_attach_shmem_idempotent() {
    // F002 stub: attach_shmem is a no-op so calling it twice must not
    // throw or crash. F003 will replace the body with the real
    // ShmemStore::init_or_attach() forward (also idempotent).
    MotEngine::attach_shmem();
    MotEngine::attach_shmem();
    CHECK(true);
}

static void test_ensure_attached_idempotent() {
    MotEngine::instance().ensure_attached();
    MotEngine::instance().ensure_attached();
    CHECK(true);
}

// F003: attach_shmem() is gated by TFP_HAVE_POSTGRES. In the unit-test
// build the macro is undefined, so the body is a deliberate no-op.
// This test pins that contract: calling attach_shmem() must not crash
// or throw, and must not depend on the predictor shmem being
// allocated (which it is not in the unit test process).
static void test_attach_shmem_no_postgres_is_noop() {
    // If a future maintainer removes the #ifdef guard, this test will
    // start crashing with "ShmemInitStruct returned null" and the
    // failure message will name this test as the trigger.
    MotEngine::attach_shmem();
    MotEngine::attach_shmem();
    MotEngine::attach_shmem();
    CHECK(true);
}

// F003: ensure_attached() must latch exactly once even when
// attach_shmem() is a no-op. The latch is the only persistent state
// we observe from the outside; we use run_tick()'s zero-return as a
// proxy for "the engine is still in a sane state after the latch".
static void test_ensure_attached_latches_with_noop_shmem() {
    // First call latches.
    MotEngine::instance().ensure_attached();
    // Subsequent calls in this backend must be a single bool check,
    // not a re-invocation of attach_shmem(). We can't directly observe
    // the latch (it's private), but the test pins the public contract
    // that ensure_attached() does not throw and that run_tick() still
    // works afterwards.
    for (int i = 0; i < 5; ++i) {
        MotEngine::instance().ensure_attached();
    }
    CHECK(MotEngine::instance().run_tick() == 0);
}

// ---- TableRegistry placeholder ----------------------------------------

static void test_table_registry_constructible() {
    TableRegistry r;
    (void) r;          // suppress unused-variable warning
    CHECK(true);
}

static void test_table_registry_find_by_source_empty() {
    TableRegistry r;
    CHECK(r.find_by_source(42u) == nullptr);
}

static void test_table_registry_find_by_mirror_empty() {
    TableRegistry r;
    // O(n) reverse scan over an empty map must return nullptr without
    // dereferencing anything.
    CHECK(r.find_by_mirror(42u) == nullptr);
}

static void test_table_registry_all_sources_empty() {
    TableRegistry r;
    CHECK(r.all_sources().empty());
}

static void test_table_registry_clear_idempotent() {
    TableRegistry r;
    r.clear();
    r.clear();
    CHECK(r.all_sources().empty());
}

static void test_table_registry_refresh_idempotent() {
    TableRegistry r;
    r.refresh();
    r.refresh();
    CHECK(r.all_sources().empty());
}

int main() {
    test_singleton_returns_same_instance();
    test_run_tick_returns_zero();
    test_run_tick_repeatable();
    test_registry_accessor_non_null();
    test_mirror_manager_accessor_non_null();
    test_router_accessor_non_null();
    test_syncer_accessor_non_null();
    test_guard_accessor_non_null();
    test_accessor_returns_same_pointer_across_calls();
    test_attach_shmem_idempotent();
    test_ensure_attached_idempotent();
    test_attach_shmem_no_postgres_is_noop();
    test_ensure_attached_latches_with_noop_shmem();
    test_table_registry_constructible();
    test_table_registry_find_by_source_empty();
    test_table_registry_find_by_mirror_empty();
    test_table_registry_all_sources_empty();
    test_table_registry_clear_idempotent();
    test_table_registry_refresh_idempotent();

    std::printf("Engine: %d passed, %d failed\n", g_passed, g_failed);
    return g_failed == 0 ? 0 : 1;
}
