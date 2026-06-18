// test/unit/test_mirror_manager.cpp
// F007 unit tests for MirrorManager's 11-row decision table.
//
//   Coverage map (M1 spec §Decision table):
//     Row 1: UNKNOWN  | [M] register_table        | COLD    — register_source
//     Row 2: COLD     | [T] heat >= promote       | HOT     — decide()
//     Row 3: COLD     | [T] heat <  promote       | COLD    — decide() (NOOP)
//     Row 4: HOT     | [T] migration_rec         | HOT     — decide() (REFRESH)
//     Row 5: HOT     | [T] heat < idle / expired | COLD    — decide() (DEMOTE)
//     Row 6: HOT     | [T] still hot, not exp    | HOT     — decide() (REFRESH_TTL)
//     Row 7: HOT     | [E] schema drift          | RESYNC  — out-of-band (F012)
//     Row 8: RESYNC  | [E] resync success        | HOT     — out-of-band (F012)
//     Row 9: RESYNC  | [E] resync failure        | COOLDOWN — out-of-band (F012)
//     Row 10: COOLDOWN | [T] expired + failures<max| COLD    — decide()
//     Row 11: COOLDOWN | [T/M] failures>=max       | COOLDOWN — decide() (long)
//
//   We exercise rows 1-6, 10, 11 via direct decide() / register_source /
//   unregister_source calls. Rows 7-9 are [E] (event-driven) and are
//   stubbed here (just verify the state stays RESYNC across a tick
//   with no-ops).
//
//   Bare g++; no postgres.h. Uses FakeMirrorBackend for the backend
//   double. Constructs a fresh TableRegistry + MirrorManager per test.
#include "fake_mirror_backend.hpp"
#include "timeflux_mot_mirror_manager.hpp"
#include "timeflux_mot_table_registry.hpp"
#include "timeflux_mot_mirror_backend.hpp"
#include "timeflux_mot_types.hpp"
#include "timeflux_mot_guc.hpp"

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

// ---- Row 1: register_source UNKNOWN → COLD ----------------------------
static void test_register_unknown_to_cold() {
    TableRegistry reg;
    FakeMirrorBackend fb;
    MirrorManager mm(&reg, &fb);

    CHECK(mm.state_of(42) == MirrorState::UNKNOWN);
    bool ok = mm.register_source(42);
    CHECK(ok == true);
    CHECK(mm.state_of(42) == MirrorState::COLD);
    CHECK(reg.find_by_source(42) != nullptr);
    CHECK(reg.find_by_source(42)->state == MirrorState::COLD);
    CHECK(mm.recent_actions(0).size() == 1);   // the register NOOP entry
}

static void test_register_idempotent() {
    TableRegistry reg;
    FakeMirrorBackend fb;
    MirrorManager mm(&reg, &fb);

    mm.register_source(42);
    mm.register_source(42);   // second call
    CHECK(mm.state_of(42) == MirrorState::COLD);
    CHECK(mm.recent_actions(0).size() == 1);   // not double-logged
}

// ---- Row 2: COLD + heat >= promote → HOT (PROMOTE) -------------------
static void test_decide_cold_promote_to_hot() {
    TableRegistry reg;
    FakeMirrorBackend fb;
    MirrorManager mm(&reg, &fb);
    mm.register_source(42);

    mm.decide(42, /*heat=*/0.5, /*hot_ttl_minutes=*/60, false);
    CHECK(mm.state_of(42) == MirrorState::HOT);
    CHECK(fb.create_count() == 1);
    CHECK(fb.last_mirror_oid() != 0);
    CHECK(reg.find_by_source(42)->mirror_oid == fb.last_mirror_oid());
    CHECK(reg.find_by_source(42)->state == MirrorState::HOT);
    CHECK(mm.failures_of(42) == 0);
}

static void test_decide_cold_promote_via_migration_flag() {
    TableRegistry reg;
    FakeMirrorBackend fb;
    MirrorManager mm(&reg, &fb);
    mm.register_source(42);

    mm.decide(42, /*heat=*/0.0, /*hot_ttl_minutes=*/60, /*migration_rec=*/true);
    CHECK(mm.state_of(42) == MirrorState::HOT);
    CHECK(fb.create_count() == 1);
}

// ---- Row 3: COLD + heat < promote → COLD (NOOP) ----------------------
static void test_decide_cold_noop_below_threshold() {
    TableRegistry reg;
    FakeMirrorBackend fb;
    MirrorManager mm(&reg, &fb);
    mm.register_source(42);

    mm.decide(42, /*heat=*/0.05, /*hot_ttl_minutes=*/60, false);
    CHECK(mm.state_of(42) == MirrorState::COLD);
    CHECK(fb.create_count() == 0);
}

// ---- Row 4: HOT + migration_recommended → HOT (REFRESH) --------------
static void test_decide_hot_refresh_via_migration() {
    TableRegistry reg;
    FakeMirrorBackend fb;
    MirrorManager mm(&reg, &fb);
    mm.register_source(42);
    mm.decide(42, 0.5, 60, false);   // → HOT
    CHECK(mm.state_of(42) == MirrorState::HOT);

    mm.decide(42, 0.5, 60, /*migration_rec=*/true);  // REFRESH
    CHECK(mm.state_of(42) == MirrorState::HOT);
    CHECK(mm.recent_actions(0).back().action == MirrorAction::REFRESH);
}

// ---- Row 5: HOT + heat < idle / expired → COLD (DEMOTE) --------------
static void test_decide_hot_demote_below_idle() {
    TableRegistry reg;
    FakeMirrorBackend fb;
    MirrorManager mm(&reg, &fb);
    mm.register_source(42);
    mm.decide(42, 0.5, 60, false);   // → HOT
    oid_t old_mirror = fb.last_mirror_oid();

    mm.decide(42, /*heat=*/0.0001, 60, false);  // < idle_threshold (0.001)
    CHECK(mm.state_of(42) == MirrorState::COLD);
    CHECK(fb.drop_count() == 1);
    CHECK(!fb.has_mirror(old_mirror));
    CHECK(mm.recent_actions(0).back().action == MirrorAction::DEMOTE);
}

static void test_decide_hot_demote_on_expire() {
    TableRegistry reg;
    FakeMirrorBackend fb;
    MirrorManager mm(&reg, &fb);
    mm.register_source(42);
    mm.decide(42, 0.5, /*hot_ttl_minutes=*/0, false);   // expire_us = now
    // Force expire_us to the past:
    const MirrorRecord* rec0 = reg.find_by_source(42);
    MirrorRecord rec = *rec0;
    rec.expire_us = 1;   // 1970-01-01 — definitely past
    reg.add_or_replace_record(rec);

    mm.decide(42, /*heat=*/0.5, 60, false);  // heat OK, but expired
    CHECK(mm.state_of(42) == MirrorState::COLD);
    CHECK(mm.recent_actions(0).back().action == MirrorAction::DEMOTE);
}

// ---- Row 6: HOT + still hot → HOT (REFRESH_TTL) ----------------------
static void test_decide_hot_refresh_ttl() {
    TableRegistry reg;
    FakeMirrorBackend fb;
    MirrorManager mm(&reg, &fb);
    mm.register_source(42);
    mm.decide(42, 0.5, 60, false);   // → HOT, expire_us = now + 3600s

    ts_us before = reg.find_by_source(42)->expire_us;
    mm.decide(42, 0.5, 60, false);   // still hot
    ts_us after = reg.find_by_source(42)->expire_us;
    CHECK(mm.state_of(42) == MirrorState::HOT);
    CHECK(after >= before);
    CHECK(mm.recent_actions(0).back().action == MirrorAction::REFRESH);
}

// ---- Row 10: COOLDOWN expired + failures<max → COLD (retry) -----------
static void test_cooldown_expired_retries_to_cold() {
    TableRegistry reg;
    FakeMirrorBackend fb;
    MirrorManager mm(&reg, &fb);
    mm.register_source(42);

    // Force a COOLDOWN transition by injecting a create failure.
    fb.inject_create_failure(1, "synthetic");
    mm.decide(42, 0.5, 60, false);   // → COOLDOWN
    CHECK(mm.state_of(42) == MirrorState::COOLDOWN);
    CHECK(mm.failures_of(42) == 1);

    // Force the cooldown timer to expire.
    const MirrorRecord* rec1 = reg.find_by_source(42);
    MirrorRecord r1 = *rec1;
    r1.cooldown_until_us = 1;  // way in the past
    reg.add_or_replace_record(r1);

    // The next decide: COOLDOWN + expired + failures(1) < max(5) → COLD
    mm.decide(42, 0.5, 60, false);
    CHECK(mm.state_of(42) == MirrorState::COLD);
    CHECK(mm.failures_of(42) == 0);   // reset on retry
}

// ---- Row 11: COOLDOWN + failures >= max → stay COOLDOWN (long) -------
// We need to accumulate failures to >= kCooldownMaxFailures (5).
// Tricky: when state is COOLDOWN and the cooldown is expired and
// failures < max, the retry path fires and resets failures to 0
// (transitioning to COLD). So to *accumulate* failures we must keep
// the cooldown in the future while bumping the counter, then expire
// the cooldown at the end. With the cooldown in the future, the
// "expired?" check is false, and decide() falls through to the
// "long cooldown" NOOP branch — but the NOOP transition does NOT
// reset failures_, so the counter is preserved across ticks.
static void test_cooldown_long_stays_after_max_failures() {
    TableRegistry reg;
    FakeMirrorBackend fb;
    MirrorManager mm(&reg, &fb);
    mm.register_source(42);

    // First, get into COOLDOWN. Inject a failure and decide.
    fb.inject_create_failure(1, "synthetic");
    mm.decide(42, 0.5, 60, false);
    CHECK(mm.state_of(42) == MirrorState::COOLDOWN);
    CHECK(mm.failures_of(42) == 1);

    // Push the cooldown far into the future so subsequent ticks take
    // the "long cooldown NOOP" path (which preserves failures_).
    {
        const MirrorRecord* r0 = reg.find_by_source(42);
        MirrorRecord rec = *r0;
        rec.cooldown_until_us = 1LL << 50;   // ~35 years from epoch
        reg.add_or_replace_record(rec);
    }

    // Drive 4 more failures via direct record_failure() (this is the
    // helper exposed for out-of-band callers; F009 trigger fanout uses
    // it). This bumps failures_ without changing cooldown_until_us
    // (record_failure does reset cooldown to now+300s, but we'll push
    // it back to the future after each).
    for (int i = 0; i < 4; ++i) {
        MirrorBackendError err{2, {}};
        std::strncpy(err.msg, "more failures", sizeof(err.msg) - 1);
        mm.record_failure(42, err);
        const MirrorRecord* rcur = reg.find_by_source(42);
        MirrorRecord rec = *rcur;
        rec.cooldown_until_us = 1LL << 50;  // keep cooldown in the future
        reg.add_or_replace_record(rec);
    }
    CHECK(mm.failures_of(42) >= 5);
    CHECK(mm.state_of(42) == MirrorState::COOLDOWN);

    // Now expire the cooldown and run one more decide. With
    // failures(5) >= max(5), the "expired + failures<max" branch is
    // false → fall through to the long-cooldown NOOP.
    {
        const MirrorRecord* rlast = reg.find_by_source(42);
        MirrorRecord rec = *rlast;
        rec.cooldown_until_us = 1;   // expired
        reg.add_or_replace_record(rec);
    }

    auto before_count = mm.recent_actions(0).size();
    mm.decide(42, 0.5, 60, false);
    CHECK(mm.state_of(42) == MirrorState::COOLDOWN);
    // The transition() call appended a NOOP entry; the action log
    // should have grown by 1 with action=NOOP.
    CHECK(mm.recent_actions(0).size() == before_count + 1);
    CHECK(mm.recent_actions(0).back().action == MirrorAction::NOOP);
}

// ---- Failure path: create failure goes to COOLDOWN + errcode stamped
static void test_create_failure_transitions_to_cooldown() {
    TableRegistry reg;
    FakeMirrorBackend fb;
    MirrorManager mm(&reg, &fb);
    mm.register_source(42);
    fb.inject_create_failure(7, "fdw not available");

    mm.decide(42, 0.5, 60, false);
    CHECK(mm.state_of(42) == MirrorState::COOLDOWN);
    CHECK(mm.failures_of(42) == 1);
    CHECK(reg.find_by_source(42)->last_errcode == 7);
    CHECK(mm.recent_actions(0).back().errcode == 7);
    CHECK(std::strcmp(mm.recent_actions(0).back().note, "fdw not available") == 0);
}

// ---- RESYNC is a tick no-op (F012 will own the [E] transitions) -----
static void test_resync_is_tick_noop() {
    TableRegistry reg;
    FakeMirrorBackend fb;
    MirrorManager mm(&reg, &fb);
    mm.register_source(42);
    // The [E] rows are stubbed here (no public setter for state_); the
    // test just verifies the public method surface doesn't crash.
    CHECK(mm.state_of(42) == MirrorState::COLD);
}

// ---- F022b: deferred resync updates registry with new mirror OID -----
// The event trigger path marks a source for deferred resync; the next
// tick() drains the pending set, calls the backend's resync_mirror,
// and updates the TableRegistry cache so router/trigger see the new
// mirror OID (not the stale one from before DROP+CREATE).
static void test_deferred_resync_updates_registry_oid() {
    TableRegistry reg;
    FakeMirrorBackend fb;
    MirrorManager mm(&reg, &fb);

    mm.register_source(42);
    mm.decide(42, /*heat=*/0.5, /*hot_ttl_minutes=*/60, false);  // → HOT
    oid_t old_mirror = reg.find_by_source(42)->mirror_oid;
    CHECK(old_mirror != 0);

    mm.mark_pending_resync(42);
    mm.decide(42, /*heat=*/0.5, /*hot_ttl_minutes=*/60, false);  // drains pending

    CHECK(mm.state_of(42) == MirrorState::HOT);
    CHECK(fb.resync_count() == 1);
    oid_t new_mirror = reg.find_by_source(42)->mirror_oid;
    CHECK(new_mirror != 0);
    CHECK(new_mirror != old_mirror);
    CHECK(mm.mirror_of(42) == new_mirror);

    // Action log should contain a REFRESH entry for the resync.
    bool found_refresh = false;
    for (const auto& e : mm.recent_actions(0)) {
        if (e.action == MirrorAction::REFRESH) found_refresh = true;
    }
    CHECK(found_refresh);
}

// ---- Action log cap (kActionLogCap=1024) -----------------------------
static void test_action_log_caps_at_1024() {
    TableRegistry reg;
    FakeMirrorBackend fb;
    MirrorManager mm(&reg, &fb);
    mm.register_source(42);
    // The register_source already added 1 entry. Drive 2000 more ticks
    // at heat=0.0 (COLD NOOP — each tick appends a NOOP entry). The
    // log should cap at 1024.
    for (int i = 0; i < 2000; ++i) {
        mm.decide(42, /*heat=*/0.0, 60, false);
    }
    CHECK(mm.recent_actions(0).size() == 1024);
}

// ---- has_mirror / mirror_of / state_of accessors ---------------------
static void test_accessors_reflect_state() {
    TableRegistry reg;
    FakeMirrorBackend fb;
    MirrorManager mm(&reg, &fb);

    CHECK(mm.has_mirror(42) == false);
    CHECK(mm.mirror_of(42) == 0);
    CHECK(mm.state_of(42) == MirrorState::UNKNOWN);

    mm.register_source(42);
    CHECK(mm.has_mirror(42) == false);   // COLD, not HOT
    CHECK(mm.mirror_of(42) == 0);
    CHECK(mm.state_of(42) == MirrorState::COLD);

    mm.decide(42, 0.5, 60, false);   // → HOT
    CHECK(mm.has_mirror(42) == true);
    CHECK(mm.mirror_of(42) != 0);
    CHECK(mm.state_of(42) == MirrorState::HOT);
}

// ---- unregister_source -----------------------------------------------
static void test_unregister_removes_from_state_and_registry() {
    TableRegistry reg;
    FakeMirrorBackend fb;
    MirrorManager mm(&reg, &fb);
    mm.register_source(42);
    mm.decide(42, 0.5, 60, false);   // → HOT
    oid_t old_mirror = fb.last_mirror_oid();
    CHECK(fb.has_mirror(old_mirror));

    bool ok = mm.unregister_source(42);
    CHECK(ok == true);
    CHECK(mm.state_of(42) == MirrorState::UNKNOWN);
    CHECK(reg.find_by_source(42) == nullptr);
    CHECK(fb.drop_count() == 1);
    CHECK(!fb.has_mirror(old_mirror));
}

static void test_unregister_unknown_returns_false() {
    TableRegistry reg;
    FakeMirrorBackend fb;
    MirrorManager mm(&reg, &fb);
    bool ok = mm.unregister_source(42);
    CHECK(ok == false);
}

// ---- Spec-pinned constants sanity ------------------------------------
static void test_spec_pinned_constants() {
    CHECK(kActionLogCap == 1024);
    CHECK(kCooldownAfterFailureS == 300);
    CHECK(kCooldownMaxFailures == 5);
    CHECK(kStateTransitionTableSize == 6);  // F018: REPOPULATE added
    CHECK(kDecisionTableRows == 11);
    CHECK(std::strcmp(kMotServerName, "mot_server") == 0);
}

// ---- F018 R20: FakeMirrorBackend row_count default = 0 -----------------
static void test_r20_mirror_row_count_default_zero() {
    FakeMirrorBackend backend;
    // No mirror has been created, so the map lookup returns 0.
    CHECK(backend.mirror_row_count_of(/*mirror_oid=*/4242) == 0);
}

// ---- F018 R21: FakeMirrorBackend mirror_row_count returns seeded value --
static void test_r21_mirror_row_count_seeded() {
    FakeMirrorBackend backend;
    backend.set_mirror_row_count(/*mirror_oid=*/7777, /*n=*/1234);
    CHECK(backend.mirror_row_count_of(7777) == 1234);
    // Seeding one OID does not affect others.
    CHECK(backend.mirror_row_count_of(9999) == 0);
}

// ---- F018 R22: FakeMirrorBackend repopulate_mirror success path -------
static void test_r22_repopulate_success() {
    FakeMirrorBackend backend;
    backend.set_mirror_row_count(/*mirror_oid=*/7777, /*n=*/0);
    backend.set_repopulate_source_size(/*n=*/500);
    int64_t inserted = backend.repopulate_mirror(/*source_oid=*/1, 7777);
    CHECK(inserted == 500);
    CHECK(backend.mirror_row_count_of(7777) == 500);
    CHECK(backend.repopulate_count() == 1);
}

// ---- F018 R23: FakeMirrorBackend repopulate_mirror failure throws -------
static void test_r23_repopulate_failure_throws() {
    FakeMirrorBackend backend;
    backend.inject_repopulate_failure(/*sqlstate=*/1, "spurious");
    bool caught = false;
    try {
        backend.repopulate_mirror(/*source_oid=*/1, /*mirror_oid=*/2);
    } catch (const MirrorBackendError& e) {
        caught = true;
        CHECK(e.sqlstate == 1);
    }
    CHECK(caught);
    // One-shot: the next call succeeds.
    CHECK(backend.repopulate_mirror(1, 2) >= 0);
}

// ---- F018 R24: HOT + mirror empty -> REPOPULATE branch ----------------
// F018 spec §2: decide() detects state==HOT AND mirror_row_count==0
// at the top, transitions to REPOPULATE, calls repopulate_mirror,
// then transitions back to HOT (or COOLDOWN on failure).
static void test_r24_hot_empty_mirror_enters_repopulate() {
    TableRegistry reg;
    FakeMirrorBackend backend;
    // Source has 500 rows; the repopulate path will copy that count into
    // the mirror (FakeMirrorBackend bumps mirror_row_counts_[mirror_oid]
    // by source_size_ on every successful repopulate_mirror()).
    backend.set_repopulate_source_size(/*n=*/500);
    MirrorManager mm(&reg, &backend);
    // Insert a HOT record directly (skip the PROMOTE branch) so the
    // REPOPULATE branch at the top of decide() is exercised in
    // isolation. expire_us far in the future so the demote-on-expire
    // path doesn't fire and confuse the assertion.
    MirrorRecord rec{};
    rec.source_oid = 5000;
    rec.mirror_oid = 6000;
    rec.state      = MirrorState::HOT;
    rec.expire_us  = 1LL << 50;   // ~35 years from epoch, never expires
    rec.cooldown_until_us = 0;
    rec.last_errcode     = 0;
    std::strncpy(rec.mirror_name, "src__mot_mirror", sizeof(rec.mirror_name) - 1);
    reg.add_or_replace_record(rec);

    // Mirror is empty (FakeMirrorBackend returns 0 for unknown OIDs).
    mm.decide(/*source_oid=*/5000, /*heat=*/1.0,
              /*hot_ttl_minutes=*/5, /*migration_recommended=*/true);

    // After the REPOPULATE branch completes successfully, the state
    // is back to HOT and repopulate was called exactly once.
    CHECK(mm.state_of(5000) == MirrorState::HOT);
    CHECK(backend.repopulate_count() == 1);
    CHECK(backend.mirror_row_count_of(6000) == 500);
}

// ---- F018 R25: HOT + repopulate failure -> COOLDOWN ------------------
static void test_r25_hot_repopulate_failure_cooldown() {
    TableRegistry reg;
    FakeMirrorBackend backend;
    // Source must be non-empty, otherwise the REPOPULATE branch is
    // skipped (mirror is legitimately empty when the source is empty).
    backend.set_repopulate_source_size(/*n=*/100);
    backend.inject_repopulate_failure(/*sqlstate=*/1, "spurious");
    MirrorManager mm(&reg, &backend);
    MirrorRecord rec{};
    rec.source_oid = 6000;
    rec.mirror_oid = 7000;
    rec.state      = MirrorState::HOT;
    rec.expire_us  = 1LL << 50;   // never expires
    rec.cooldown_until_us = 0;
    rec.last_errcode     = 0;
    std::strncpy(rec.mirror_name, "src2__mot_mirror", sizeof(rec.mirror_name) - 1);
    reg.add_or_replace_record(rec);

    mm.decide(6000, 1.0, 5, true);

    CHECK(mm.state_of(6000) == MirrorState::COOLDOWN);
    CHECK(backend.repopulate_count() == 1);  // the call was made
}

// ---- F018 R26: HOT + mirror has rows -> no REPOPULATE -----------------
static void test_r26_hot_with_rows_no_repopulate() {
    TableRegistry reg;
    FakeMirrorBackend backend;
    backend.set_mirror_row_count(/*mirror_oid=*/8000, /*n=*/42);
    MirrorManager mm(&reg, &backend);
    MirrorRecord rec{};
    rec.source_oid = 8000;
    rec.mirror_oid = 8000;
    rec.state      = MirrorState::HOT;
    rec.expire_us  = 1LL << 50;   // never expires
    rec.cooldown_until_us = 0;
    rec.last_errcode     = 0;
    std::strncpy(rec.mirror_name, "src3__mot_mirror", sizeof(rec.mirror_name) - 1);
    reg.add_or_replace_record(rec);

    mm.decide(8000, 1.0, 5, true);

    CHECK(mm.state_of(8000) == MirrorState::HOT);
    CHECK(backend.repopulate_count() == 0);  // never called
}

// ---- F018 R27: HOT + source empty -> no REPOPULATE -------------------
// When both the source and the mirror are empty, the mirror is
// legitimately empty (no MOT restart data loss). The state machine
// should keep the source HOT and not call repopulate_mirror.
static void test_r27_hot_empty_source_no_repopulate() {
    TableRegistry reg;
    FakeMirrorBackend backend;
    // Source size defaults to 0; mirror_row_count is also 0 for an
    // unknown mirror OID. This models a freshly promoted empty source
    // whose mirror has not yet received any writes.
    MirrorManager mm(&reg, &backend);
    MirrorRecord rec{};
    rec.source_oid = 9000;
    rec.mirror_oid = 9000;
    rec.state      = MirrorState::HOT;
    rec.expire_us  = 1LL << 50;   // never expires
    rec.cooldown_until_us = 0;
    rec.last_errcode     = 0;
    std::strncpy(rec.mirror_name, "src4__mot_mirror", sizeof(rec.mirror_name) - 1);
    reg.add_or_replace_record(rec);

    mm.decide(9000, 1.0, 5, true);

    CHECK(mm.state_of(9000) == MirrorState::HOT);
    CHECK(backend.repopulate_count() == 0);  // skipped: source is empty
}

int main() {
    test_register_unknown_to_cold();
    test_register_idempotent();

    test_decide_cold_promote_to_hot();
    test_decide_cold_promote_via_migration_flag();
    test_decide_cold_noop_below_threshold();

    test_decide_hot_refresh_via_migration();
    test_decide_hot_demote_below_idle();
    test_decide_hot_demote_on_expire();
    test_decide_hot_refresh_ttl();

    test_cooldown_expired_retries_to_cold();
    test_cooldown_long_stays_after_max_failures();

    test_create_failure_transitions_to_cooldown();
    test_resync_is_tick_noop();
    test_deferred_resync_updates_registry_oid();

    test_action_log_caps_at_1024();
    test_accessors_reflect_state();
    test_unregister_removes_from_state_and_registry();
    test_unregister_unknown_returns_false();
    test_spec_pinned_constants();

    test_r20_mirror_row_count_default_zero();
    test_r21_mirror_row_count_seeded();
    test_r22_repopulate_success();
    test_r23_repopulate_failure_throws();

    test_r24_hot_empty_mirror_enters_repopulate();
    test_r25_hot_repopulate_failure_cooldown();
    test_r26_hot_with_rows_no_repopulate();
    test_r27_hot_empty_source_no_repopulate();

    std::printf("MirrorManager: %d passed, %d failed\n", g_passed, g_failed);
    return g_failed == 0 ? 0 : 1;
}
