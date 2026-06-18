// test/unit/test_trigger_helpers.cpp
// F008 unit test. Exercises the pure-C++ surface of the trigger fanout:
//   - MirrorManager::trigger_write_mirror returns 0 when source unknown
//   - MirrorManager::trigger_write_mirror returns mirror_of() when HOT
//   - MirrorManager::record_trigger_failure rate-limits within
//     kTriggerWarningRateLimitS seconds
//   - The full SPI write path is F009; F008 only validates the
//     bookkeeping side-effects on the pure C++ class.
#include "timeflux_mot_engine.hpp"
#include "timeflux_mot_mirror_manager.hpp"
#include "timeflux_mot_table_registry.hpp"
#include "timeflux_mot_mirror_backend.hpp"
#include "timeflux_mot_types.hpp"
#include "fake_mirror_backend.hpp"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <thread>
#include <chrono>

using namespace timeflux::mot;
using namespace timeflux::mot::test;

static int g_passed = 0;
static int g_failed = 0;

#define CHECK(cond)                                                       \
    do {                                                                  \
        if (cond) { ++g_passed; }                                         \
        else {                                                            \
            ++g_failed;                                                   \
            std::fprintf(stderr, "FAIL %s:%d  %s\n",                      \
                         __FILE__, __LINE__, #cond);                      \
        }                                                                 \
    } while (0)

// ---- T1: trigger_write_mirror returns 0 for unknown source ----------
static void t1_unknown_source_returns_zero() {
    TableRegistry reg;
    FakeMirrorBackend fb;
    MirrorManager mm(&reg, &fb);
    oid_t result = mm.trigger_write_mirror(/*oid=*/123, "INSERT",
                                          nullptr, 0, nullptr, 0);
    CHECK(result == 0);
}

// ---- T2: trigger_write_mirror returns 0 when COLD (has_mirror false)
static void t2_cold_source_returns_zero() {
    TableRegistry reg;
    FakeMirrorBackend fb;
    MirrorManager mm(&reg, &fb);
    mm.register_source(/*source_oid=*/200, "public.t1", "test_server");
    // After register_source, state is COLD — has_mirror() returns false.
    CHECK(mm.state_of(200) == MirrorState::COLD);
    oid_t result = mm.trigger_write_mirror(/*oid=*/200, "INSERT",
                                          nullptr, 0, nullptr, 0);
    CHECK(result == 0);
}

// ---- T3: trigger_write_mirror returns 0 when extern ptr is null ------
// F008 originally asserted the shell returns mirror_of() when HOT.
// F009 changed the architecture: the actual SPI write is in
// src/timeflux_mot_trigger_og.cpp (not linked in this unit test), and
// the shell here just gates + delegates. When the extern function
// pointer is null (unit-test build), the shell early-returns 0.
// The full HOT → mirror_oid path is covered by the F009 integration
// test test_write_fanout.cpp (which links a stub SPI TU).
static void t3_hot_source_og_nullptr_returns_zero() {
    TableRegistry reg;
    FakeMirrorBackend fb;
    MirrorManager mm(&reg, &fb);
    mm.register_source(/*source_oid=*/300, "public.t2", "test_server");
    // Drive the state machine to HOT via decide() with high heat.
    mm.decide(/*source_oid=*/300, /*heat=*/0.9, /*hot_ttl_min=*/10,
              /*migration_recommended=*/false);
    CHECK(mm.state_of(300) == MirrorState::HOT);
    oid_t mirror = mm.mirror_of(300);
    CHECK(mirror != 0);  // state machine did set up a mirror
    // F009: shell early-returns 0 when the OG TU is not linked
    // (the unit-test build). The HOT gating here is verified by T1/T2
    // of test_trigger_fanout.cpp; the SPI body that does the actual
    // write is verified by test_write_fanout.cpp.
    oid_t result = mm.trigger_write_mirror(/*oid=*/300, "INSERT",
                                          nullptr, 0, nullptr, 0);
    CHECK(result == 0);
}

// ---- T4: record_trigger_failure first call emits ---------------------
static void t4_record_trigger_failure_first_call() {
    TableRegistry reg;
    FakeMirrorBackend fb;
    MirrorManager mm(&reg, &fb);
    mm.register_source(/*source_oid=*/400, "public.t3", "test_server");
    MirrorBackendError err{};
    err.sqlstate = 0;
    std::strncpy(err.msg, "test failure", sizeof(err.msg) - 1);
    bool emit1 = mm.record_trigger_failure(400, err);
    CHECK(emit1 == true);  // first call: should emit
    // After the failure, state should be COOLDOWN (record_failure path).
    CHECK(mm.state_of(400) == MirrorState::COOLDOWN);
}

// ---- T5: record_trigger_failure second-call-within-window suppresses
static void t5_record_trigger_failure_rate_limit() {
    TableRegistry reg;
    FakeMirrorBackend fb;
    MirrorManager mm(&reg, &fb);
    mm.register_source(/*source_oid=*/500, "public.t4", "test_server");
    MirrorBackendError err{};
    std::strncpy(err.msg, "test failure", sizeof(err.msg) - 1);
    bool emit1 = mm.record_trigger_failure(500, err);
    CHECK(emit1 == true);
    // Immediate second call (within < 60s of first) should be suppressed.
    bool emit2 = mm.record_trigger_failure(500, err);
    CHECK(emit2 == false);
}

// ---- T6: per-OID isolation: warn(A) emits even after warn(B) --------
static void t6_per_oid_isolation() {
    TableRegistry reg;
    FakeMirrorBackend fb;
    MirrorManager mm(&reg, &fb);
    mm.register_source(/*source_oid=*/600, "public.t5", "test_server");
    mm.register_source(/*source_oid=*/700, "public.t6", "test_server");
    MirrorBackendError err{};
    std::strncpy(err.msg, "test failure", sizeof(err.msg) - 1);
    CHECK(mm.record_trigger_failure(600, err) == true);
    CHECK(mm.record_trigger_failure(700, err) == true);  // different OID
    CHECK(mm.record_trigger_failure(600, err) == false); // same OID, throttled
}

// ---- T7: spec-pinned constants present --------------------------------
static void t7_constants_present() {
    CHECK(std::strcmp(kTriggerNamePrefix, "tfp_mot_mirror_write_") == 0);
    CHECK(kTriggerWarningRateLimitS == 60);
    CHECK(kTriggerFailureModeWarn   == 0);
    CHECK(kTriggerFailureModeStrict == 1);
}

int main() {
    t1_unknown_source_returns_zero();
    t2_cold_source_returns_zero();
    t3_hot_source_og_nullptr_returns_zero();
    t4_record_trigger_failure_first_call();
    t5_record_trigger_failure_rate_limit();
    t6_per_oid_isolation();
    t7_constants_present();
    std::printf("test_trigger_helpers (F008): %d passed, %d failed\n",
                g_passed, g_failed);
    return g_failed == 0 ? 0 : 1;
}
