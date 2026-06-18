// test/unit/test_resource_guard.cpp
// F014 unit tests for ResourceGuard's pure-C++ algorithm.
//
//   Coverage map (M5 spec §决策流程 + §M5 阶段集成测试门限):
//     G1  would_exceed_after_promote: under cap -> false
//     G2  would_exceed_after_promote: at cap (count == max) -> true
//     G3  would_exceed_after_promote: above cap (count > max) -> true
//     G4  would_exceed_after_promote: mot_soft_limit_reached stub -> false in v0.1
//     G5  prune_to_fit: empty HOT set -> returns false (can't make room)
//     G6  prune_to_fit: 1 HOT mirror, under cap -> returns false (no need)
//     G7  prune_to_fit: 5 HOT mirrors at cap=2, target_oid is the
//         hottest -> demotes the 2 coldest, returns true; result:
//         HOT count drops to 2, target_oid still registered (COLD
//         post-prune because we haven't promoted it yet)
//     G8  prune_to_fit: 5 HOT mirrors at cap=2, target_oid is itself
//         the coldest -> target_oid is skipped (we don't prune
//         ourselves before we promote), demotes the other 2, returns
//         true
//     G9  prune_to_fit: when no heat-lookup is wired (default ctor +
//         registry full), returns false (can't sort, can't prune)
//     G10 mot_soft_limit_reached: v0.1 stub always returns false
//     G11 mot_soft_limit_reached_og pointer: when flipped to a stub
//         that returns true, would_exceed_after_promote honors the
//         second gate (soft-limit) and returns true (F024).
//
//   The test uses FakeMirrorBackend as the backend; the heat lookup
//   is a static function that reads from a std::map<oid_t, double>
//   keyed by OID. The map is shared via a static pointer (the
//   "cookie" in the heat-lookup signature), exactly mirroring how
//   the production code will pass a pointer to the predictor's
//   HeatMap shmem.
#include "timeflux_mot_resource_guard.hpp"
#include "timeflux_mot_mirror_manager.hpp"
#include "timeflux_mot_table_registry.hpp"
#include "timeflux_mot_mirror_backend.hpp"
#include "timeflux_mot_types.hpp"
#include "timeflux_mot_guc.hpp"   // guc_resource_max_mirrors
#include "fake_mirror_backend.hpp"

#include <cstdio>
#include <cstring>
#include <map>
#include <vector>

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

// ---- Heat lookup (test-only) -------------------------------------------
// The cookie points to this map. Production passes a pointer to the
// predictor's HeatMap; the unit test passes a pointer to a test
// std::map. The function signature is identical.
static double test_heat_lookup(oid_t o, void* cookie) {
    std::map<oid_t, double>* m =
        static_cast<std::map<oid_t, double>*>(cookie);
    if (m == nullptr) return 0.0;
    auto it = m->find(o);
    if (it == m->end()) return 0.0;
    return it->second;
}

// The test seeds heat via the heat-lookup function's cookie, not via
// MirrorRecord. MirrorRecord has no `heat` field; the ResourceGuard
// sorts by the heat-lookup function's return value, NOT by anything
// in MirrorRecord. The test uses mk_hot_record to register HOT
// records with the registry, and the heat-lookup function reads the
// per-test std::map<oid_t, double> via the cookie pointer.

static void mk_hot_record(TableRegistry& reg, oid_t source_oid,
                          oid_t mirror_oid) {
    MirrorRecord r{};
    r.source_oid = source_oid;
    r.mirror_oid = mirror_oid;
    r.state      = MirrorState::HOT;
    reg.add_or_replace_record(r);
}

static void set_guc_max_mirrors(int n) {
    guc_resource_max_mirrors = n;
}

// ---- G1: under cap ----------------------------------------------------
static void test_g1_under_cap_returns_false() {
    TableRegistry reg;
    FakeMirrorBackend fb;
    MirrorManager mm(&reg, &fb);
    ResourceGuard g(&reg, &mm, &test_heat_lookup, nullptr);
    set_guc_max_mirrors(32);

    mk_hot_record(reg, 101, 1001);
    mk_hot_record(reg, 102, 1002);
    CHECK(g.would_exceed_after_promote(999) == false);  // 2 HOT, cap 32
}

// ---- G2: at cap -------------------------------------------------------
static void test_g2_at_cap_returns_true() {
    TableRegistry reg;
    FakeMirrorBackend fb;
    MirrorManager mm(&reg, &fb);
    ResourceGuard g(&reg, &mm, &test_heat_lookup, nullptr);
    set_guc_max_mirrors(2);

    mk_hot_record(reg, 101, 1001);
    mk_hot_record(reg, 102, 1002);
    // 2 HOT, cap 2 -> promoting a 3rd would exceed.
    CHECK(g.would_exceed_after_promote(999) == true);
}

// ---- G3: above cap (impossible in normal flow, but defensive) --------
static void test_g3_above_cap_returns_true() {
    TableRegistry reg;
    FakeMirrorBackend fb;
    MirrorManager mm(&reg, &fb);
    ResourceGuard g(&reg, &mm, &test_heat_lookup, nullptr);
    set_guc_max_mirrors(1);

    mk_hot_record(reg, 101, 1001);
    mk_hot_record(reg, 102, 1002);
    // 2 HOT, cap 1 -> already over.
    CHECK(g.would_exceed_after_promote(999) == true);
}

// ---- G4: mot_soft_limit_reached v0.1 stub is always false ------------
static void test_g4_soft_limit_stub_false() {
    TableRegistry reg;
    FakeMirrorBackend fb;
    MirrorManager mm(&reg, &fb);
    ResourceGuard g(&reg, &mm, &test_heat_lookup, nullptr);
    CHECK(g.mot_soft_limit_reached() == false);
}

// ---- G5: prune_to_fit with empty HOT set ------------------------------
static void test_g5_prune_empty_returns_false() {
    TableRegistry reg;
    FakeMirrorBackend fb;
    MirrorManager mm(&reg, &fb);
    ResourceGuard g(&reg, &mm, &test_heat_lookup, nullptr);
    set_guc_max_mirrors(2);
    // No HOT records. prune_to_fit can't make room (there's nothing
    // to demote). Returns false.
    CHECK(g.prune_to_fit(999) == false);
}

// ---- G6: prune_to_fit when under cap returns false (no work) ---------
static void test_g6_prune_under_cap_returns_false() {
    TableRegistry reg;
    FakeMirrorBackend fb;
    MirrorManager mm(&reg, &fb);
    ResourceGuard g(&reg, &mm, &test_heat_lookup, nullptr);
    set_guc_max_mirrors(10);

    mk_hot_record(reg, 101, 1001);
    // 1 HOT, cap 10 -> no need to prune.
    CHECK(g.prune_to_fit(999) == false);
}

// ---- G7: prune_to_fit at cap demotes the coldest, hottest target ----
//
//   5 HOT records with heat {A=0.1, B=0.5, C=0.9, D=0.3, E=0.7}.
//   target_oid = C (the hottest). cap = 2 -> prune_to_fit must demote
//   the 2 coldest (A, D) so the resulting HOT count is 2 (B, E) and
//   there's room for C. After prune_to_fit, target_oid C is still
//   registered but in COLD (we haven't promoted it yet — the caller
//   is decide(), which promotes after prune).
static void test_g7_prune_at_cap_demotes_coldest() {
    TableRegistry reg;
    FakeMirrorBackend fb;
    MirrorManager mm(&reg, &fb);
    std::map<oid_t, double> heats = {
        {101, 0.1}, {102, 0.5}, {103, 0.9}, {104, 0.3}, {105, 0.7}};
    ResourceGuard g(&reg, &mm, &test_heat_lookup, &heats);
    set_guc_max_mirrors(2);

    for (oid_t src : {101, 102, 103, 104, 105}) {
        mk_hot_record(reg, src, 1000 + src);
    }
    CHECK(reg.size() == 5);

    bool pruned = g.prune_to_fit(103);  // target = C (hottest)
    CHECK(pruned == true);
    // A (101) and D (104) were the two coldest; should now be COLD.
    CHECK(mm.state_of(101) == MirrorState::COLD);
    CHECK(mm.state_of(104) == MirrorState::COLD);
    // B (102) and E (105) should still be HOT.
    CHECK(mm.state_of(102) == MirrorState::HOT);
    CHECK(mm.state_of(105) == MirrorState::HOT);
    // C (103) — the target — should still be HOT (caller hasn't
    // promoted yet; prune_to_fit doesn't touch it).
    CHECK(mm.state_of(103) == MirrorState::HOT);
    // Backend: two drop_mirror calls.
    CHECK(fb.drop_count() == 2);
}

// ---- G8: prune_to_fit with target as the coldest (target is skipped) -
//   Same 5 HOT records; target_oid = A (the coldest, heat=0.1). cap=2.
//   prune_to_fit must NOT demote A (it's the target); demotes the
//   next coldest (D=0.3), then needs one more for room; since A is
//   still HOT, the next coldest available is B (0.5). After prune:
//   A=still-HOT (target), D=COLD, B=COLD, C=HOT, E=HOT.
static void test_g8_prune_skips_target_oid() {
    TableRegistry reg;
    FakeMirrorBackend fb;
    MirrorManager mm(&reg, &fb);
    std::map<oid_t, double> heats = {
        {101, 0.1}, {102, 0.5}, {103, 0.9}, {104, 0.3}, {105, 0.7}};
    ResourceGuard g(&reg, &mm, &test_heat_lookup, &heats);
    set_guc_max_mirrors(2);

    for (oid_t src : {101, 102, 103, 104, 105}) {
        mk_hot_record(reg, src, 1000 + src);
    }

    bool pruned = g.prune_to_fit(101);  // target = A (coldest)
    CHECK(pruned == true);
    // A is the target — must not be pruned.
    CHECK(mm.state_of(101) == MirrorState::HOT);
    // D and B were the two we needed to evict.
    CHECK(mm.state_of(104) == MirrorState::COLD);
    CHECK(mm.state_of(102) == MirrorState::COLD);
    // C and E survive.
    CHECK(mm.state_of(103) == MirrorState::HOT);
    CHECK(mm.state_of(105) == MirrorState::HOT);
    CHECK(fb.drop_count() == 2);
}

// ---- G9: prune_to_fit with no heat-lookup wired (default ctor) -------
//   Unit test for the safety contract: if heat_lookup_fn_ is null,
//   prune_to_fit must not crash and must return false (we can't
//   sort without heat info). This guards the default-ctor path
//   where the ResourceGuard has no heat source.
static void test_g9_prune_no_heat_lookup_returns_false() {
    TableRegistry reg;
    FakeMirrorBackend fb;
    MirrorManager mm(&reg, &fb);
    ResourceGuard g;  // default ctor: heat_lookup_fn_ == nullptr
    set_guc_max_mirrors(1);
    mk_hot_record(reg, 101, 1001);
    // Default-ctor guard has reg_==nullptr, so would_exceed returns
    // false (registry not wired). prune_to_fit also returns false.
    CHECK(g.would_exceed_after_promote(999) == false);
    CHECK(g.prune_to_fit(999) == false);
}

// ---- G10: mot_soft_limit_reached returns false (v0.1 stub) -----------
static void test_g10_soft_limit_v01_stub() {
    TableRegistry reg;
    FakeMirrorBackend fb;
    MirrorManager mm(&reg, &fb);
    ResourceGuard g(&reg, &mm, &test_heat_lookup, nullptr);
    // Even with the registry at cap, the soft-limit gate is the
    // second gate; the first (count) gate already returned true.
    // The soft-limit method itself always returns false in v0.1.
    set_guc_max_mirrors(1);
    mk_hot_record(reg, 101, 1001);
    CHECK(g.mot_soft_limit_reached() == false);
    // would_exceed returns true because of the count gate, not the
    // soft-limit gate.
    CHECK(g.would_exceed_after_promote(999) == true);
}

// ---- G11: mot_soft_limit_reached_og pointer wired -> would_exceed returns true ------
// F024: the F015 stub always returns false; in v0.2 the production .so
// assigns g_mot_soft_limit_reached_og to a real probe. Unit tests can
// flip the pointer to a stub that returns true and assert that
// would_exceed_after_promote now reads it via the second gate.
static bool g11_flip_returns_true() { return true; }

static void test_g11_mot_soft_limit_pointer_wired() {
    // Save and restore the function pointer so we don't leak test state.
    auto saved = g_mot_soft_limit_reached_og;
    g_mot_soft_limit_reached_og = &g11_flip_returns_true;

    // Wire a real registry/MirrorManager with NO HOT records and a
    // high cap, so the first (count) gate returns false. The
    // would_exceed_after_promote call must then short-circuit to
    // true on the second gate (mot_soft_limit_reached() reads the
    // flipped pointer). We cannot use the default-ctor ResourceGuard
    // here because its reg_==nullptr early-returns false before
    // the soft-limit gate is reached.
    TableRegistry reg;
    FakeMirrorBackend fb;
    MirrorManager mm(&reg, &fb);
    ResourceGuard rg(&reg, &mm, &test_heat_lookup, nullptr);
    set_guc_max_mirrors(32);  // cap well above current HOT count (0)

    bool got = rg.would_exceed_after_promote(/*source_oid=*/4242);
    std::fprintf(stderr, "G11 would_exceed_after_promote (soft-limit forced): %d\n", (int)got);
    CHECK(got == true);

    g_mot_soft_limit_reached_og = saved;
}

// ---- Spec-pinned constant assertion -----------------------------------
// Make sure kPruneBatchSize stays at 1; if a future maintainer changes
// it, the unit test fails so the change is intentional and reviewed.
static void test_prune_batch_size_constant_pinned() {
    CHECK(kPruneBatchSize == 1);
}

int main() {
    test_g1_under_cap_returns_false();
    test_g2_at_cap_returns_true();
    test_g3_above_cap_returns_true();
    test_g4_soft_limit_stub_false();
    test_g5_prune_empty_returns_false();
    test_g6_prune_under_cap_returns_false();
    test_g7_prune_at_cap_demotes_coldest();
    test_g8_prune_skips_target_oid();
    test_g9_prune_no_heat_lookup_returns_false();
    test_g10_soft_limit_v01_stub();
    test_g11_mot_soft_limit_pointer_wired();
    test_prune_batch_size_constant_pinned();
    std::printf("test_resource_guard (F014): %d passed, %d failed\n",
                g_passed, g_failed);
    return g_failed == 0 ? 0 : 1;
}
