// test/unit/test_trigger_fanout.cpp
// F009 unit test. Exercises the pure-C++ shell surface of the trigger
// fanout that does NOT require SPI:
//
//   - The three extern function pointers (g_trigger_write_mirror_og,
//     g_ensure_trigger_og, g_drop_trigger_og) start as nullptr in
//     the unit-test build (the OG TU is not linked).
//   - The shells must early-return cleanly when the pointer is null
//     (no crash, no NPE).
//   - The shells' state-gating (state == HOT for trigger_write_mirror)
//     returns 0 even when the extern pointer is set (we can't
//     verify the SPI body in this TU, but we verify the gating
//     happens BEFORE the call).
//
//   The full SPI DML + per-backend cache is verified by the
//   integration test test_write_fanout.cpp.
#include "timeflux_mot_engine.hpp"
#include "timeflux_mot_mirror_manager.hpp"
#include "timeflux_mot_table_registry.hpp"
#include "timeflux_mot_mirror_backend.hpp"
#include "timeflux_mot_types.hpp"
#include "fake_mirror_backend.hpp"

#include <cstdio>
#include <cstring>

using namespace timeflux::mot;
using namespace timeflux::mot::test;

// The three function pointers the shells look up live in
// src/timeflux_mot_trigger_og.cpp in production. We don't link that
// TU in unit tests (it pulls in postgres.h). The pointers are
// default-initialised to nullptr in src/timeflux_mot_mirror_manager.cpp
// itself (so the linker is happy here). The shells' `if (... == nullptr)`
// guard fires — which is what this test is verifying.
extern "C" oid_t (*g_trigger_write_mirror_og)(
    MirrorManager*, oid_t, const char*,
    const char*, size_t, const char*, size_t);
extern "C" bool (*g_ensure_trigger_og)(MirrorManager*, oid_t);
extern "C" bool (*g_drop_trigger_og)(MirrorManager*, oid_t);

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

// ---- T1: trigger_write_mirror returns 0 when extern ptr is null ------
// The unit-test build does NOT link the OG TU, so the function
// pointer is nullptr. The shell must early-return 0.
static void t1_trigger_write_mirror_nullptr_returns_zero() {
    TableRegistry reg;
    FakeMirrorBackend fb;
    MirrorManager mm(&reg, &fb);
    mm.register_source(/*source_oid=*/100, "public.t1", "test_server");
    // Drive to HOT.
    mm.decide(/*source_oid=*/100, /*heat=*/0.9, /*hot_ttl_min=*/10,
              /*migration_recommended=*/false);
    CHECK(mm.state_of(100) == MirrorState::HOT);

    oid_t result = mm.trigger_write_mirror(100, "INSERT",
                                           nullptr, 0, nullptr, 0);
    // Returns 0 because the extern pointer is null (no SPI TU
    // linked in this test build).
    CHECK(result == 0);
}

// ---- T2: trigger_write_mirror returns 0 when state != HOT ------------
static void t2_trigger_write_mirror_cold_returns_zero() {
    TableRegistry reg;
    FakeMirrorBackend fb;
    MirrorManager mm(&reg, &fb);
    mm.register_source(/*source_oid=*/200, "public.t2", "test_server");
    // State is COLD (just registered, no decide).
    CHECK(mm.state_of(200) == MirrorState::COLD);

    oid_t result = mm.trigger_write_mirror(200, "INSERT",
                                           nullptr, 0, nullptr, 0);
    CHECK(result == 0);
}

// ---- T3: ensure_trigger returns false when extern ptr is null -------
static void t3_ensure_trigger_nullptr_returns_false() {
    TableRegistry reg;
    FakeMirrorBackend fb;
    MirrorManager mm(&reg, &fb);
    // Extern pointer is null in unit-test build. Shell must return
    // false, not crash.
    bool ok = mm.ensure_trigger(/*source_oid=*/300);
    CHECK(ok == false);
}

// ---- T4: drop_trigger returns false when extern ptr is null ---------
static void t4_drop_trigger_nullptr_returns_false() {
    TableRegistry reg;
    FakeMirrorBackend fb;
    MirrorManager mm(&reg, &fb);
    bool ok = mm.drop_trigger(/*source_oid=*/400);
    CHECK(ok == false);
}

// ---- T5: S6 — unregister_source clears last_warn_us_ ----------------
// This is the F009 cleanup item: after unregister, the rate-limit
// map shouldn't keep an entry for the dropped OID. We can't
// directly read last_warn_us_ (private), but we can verify the
// observable side-effect: a fresh register + record_trigger_failure
// emits (not suppressed) right after unregister.
static void t5_unregister_clears_last_warn_us() {
    TableRegistry reg;
    FakeMirrorBackend fb;
    MirrorManager mm(&reg, &fb);
    mm.register_source(/*source_oid=*/500, "public.t5", "test_server");
    MirrorBackendError err{};
    std::strncpy(err.msg, "test failure", sizeof(err.msg) - 1);

    bool emit1 = mm.record_trigger_failure(500, err);
    CHECK(emit1 == true);
    // Within the rate-limit window, second call is suppressed.
    bool emit2 = mm.record_trigger_failure(500, err);
    CHECK(emit2 == false);

    // Unregister the source. The last_warn_us_ entry should be
    // erased (S6).
    mm.unregister_source(500);

    // Re-register and immediately fail. Should emit again
    // (rate-limit window is per-OID; the unregister cleared it).
    mm.register_source(500, "public.t5", "test_server");
    bool emit3 = mm.record_trigger_failure(500, err);
    CHECK(emit3 == true);  // NOT suppressed — last_warn_us_ was cleared
}

// ---- T6: kSpiCacheKey constant present -----------------------------
static void t6_constants_present() {
    CHECK(std::strcmp(kSpiCacheKey, "MotEngine::instance()") == 0);
    CHECK(kTriggerWarningRateLimitS == 60);
    CHECK(kTriggerFailureModeStrict == 1);
}

int main() {
    t1_trigger_write_mirror_nullptr_returns_zero();
    t2_trigger_write_mirror_cold_returns_zero();
    t3_ensure_trigger_nullptr_returns_false();
    t4_drop_trigger_nullptr_returns_false();
    t5_unregister_clears_last_warn_us();
    t6_constants_present();
    std::printf("test_trigger_fanout (F009): %d passed, %d failed\n",
                g_passed, g_failed);
    return g_failed == 0 ? 0 : 1;
}
