// test/unit/test_router.cpp
// F010 unit tests for Router::rewrite_if_hot.
//
//   Pure C++ — no postgres.h, no openGauss server. The test
//   constructs RouterQueryDesc / RouterPlannedStmt / RouterRTE mocks
//   on the stack and exercises the algorithm against a TableRegistry
//   populated with add_or_replace_record().
//
//   Coverage map (M3 spec §M3 阶段集成测试门限 + §改写算法):
//     T1  Empty rtable -> returns false
//     T2  RTE_RELATION hit (state==HOT) -> rewritten
//     T3  RTE_RELATION miss (not in registry) -> pass-through
//     T4  RTE_SUBQUERY -> skipped
//     T5  RTE_JOIN -> skipped
//     T6  RELKIND_VIEW (view rte) -> skipped
//     T7  RELKIND_FOREIGN_TABLE (mirror-as-source) -> skipped
//     T8  state == COLD (registered but not promoted) -> skipped
//     T9  state == RESYNC -> skipped
//     T10 state == HOT but mirror_oid == kInvalidOid -> skipped
//     T11 Mixed rtable (5 entries: 1 hit, 1 miss, 1 SUBQUERY,
//         1 JOIN, 1 view) -> only the hit rewritten, returns true
//     T12 rtable.size() == kMaxRtableSizeForRewrite (1024) -> still
//         processes (boundary: <= allowed)
//     T13 rtable.size() == kMaxRtableSizeForRewrite + 1 (1025) ->
//         pass-through, returns false (boundary: > rejected)
//     T14 qd == nullptr -> returns false
//     T15 reg == nullptr -> returns false
//     T16 qd->plannedstmt == nullptr -> returns false
//     T17 The algorithm does not mutate rte.eref_alias_len (sentinel
//         field) — verifies the algorithm only touches relid
//     T18 rte->relid for a hit matches rec->mirror_oid exactly
//     T19 Spec-pinned constants present (sanity: the test binary
//         also pins the values so a future maintainer who tries to
//         change kMaxRtableSizeForRewrite or kOperationSelect sees
//         the test fail)
//     T20 operation == CMD_INSERT -> not rewritten (per JSON F010
//         step description: "CMD_INSERT 跳过")
//     T21 operation == CMD_UPDATE -> not rewritten
//     T22 operation == CMD_DELETE -> not rewritten
#include "timeflux_mot_router.hpp"
#include "timeflux_mot_table_registry.hpp"
#include "timeflux_mot_types.hpp"

#include <cstdio>
#include <cstring>
#include <vector>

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

// Build a RouterRTE with the given fields. Default eref_alias_len
// sentinel is 7 (just a non-zero "I was here" value) so T17 can
// verify the algorithm leaves it alone.
static RouterRTE mk_rte(oid_t relid, RouterRTEKind k, RouterRelKind rk,
                        int eref_sentinel = 7) {
    RouterRTE r{};
    r.relid          = relid;
    r.rtekind        = k;
    r.relkind        = rk;
    r.eref_alias_len = eref_sentinel;
    return r;
}

// Build a MirrorRecord for the registry.
static MirrorRecord mk_rec(oid_t source_oid, oid_t mirror_oid,
                           MirrorState st) {
    MirrorRecord r{};
    r.source_oid = source_oid;
    r.mirror_oid = mirror_oid;
    r.state      = st;
    return r;
}

// ---- T1: empty rtable -> false --------------------------------------
static void t1_empty_rtable() {
    TableRegistry reg;
    Router router;
    RouterPlannedStmt pstmt;  // empty rtable
    RouterQueryDesc qd{RouterCmdType::CMD_SELECT, &pstmt};
    bool rewrote = router.rewrite_if_hot(&qd, &reg);
    CHECK(rewrote == false);
    CHECK(pstmt.rtable.size() == 0);
}

// ---- T2: RTE_RELATION hit (state==HOT) -> rewritten ------------------
static void t2_hot_rel_relation_rewritten() {
    TableRegistry reg;
    reg.add_or_replace_record(mk_rec(/*source_oid=*/100, /*mirror_oid=*/900,
                                     MirrorState::HOT));

    Router router;
    RouterPlannedStmt pstmt;
    pstmt.rtable.push_back(mk_rte(100, RouterRTEKind::RTE_RELATION,
                                  RouterRelKind::RELKIND_RELATION));
    RouterQueryDesc qd{RouterCmdType::CMD_SELECT, &pstmt};
    bool rewrote = router.rewrite_if_hot(&qd, &reg);
    CHECK(rewrote == true);
    CHECK(pstmt.rtable[0].relid == 900);  // mirror_oid
}

// ---- T3: RTE_RELATION miss (not in registry) -> pass-through ---------
static void t3_unknown_source_passthrough() {
    TableRegistry reg;  // empty

    Router router;
    RouterPlannedStmt pstmt;
    pstmt.rtable.push_back(mk_rte(200, RouterRTEKind::RTE_RELATION,
                                  RouterRelKind::RELKIND_RELATION));
    RouterQueryDesc qd{RouterCmdType::CMD_SELECT, &pstmt};
    bool rewrote = router.rewrite_if_hot(&qd, &reg);
    CHECK(rewrote == false);
    CHECK(pstmt.rtable[0].relid == 200);  // unchanged
}

// ---- T4: RTE_SUBQUERY -> skipped -------------------------------------
static void t4_subquery_rte_skipped() {
    TableRegistry reg;
    reg.add_or_replace_record(mk_rec(300, 800, MirrorState::HOT));

    Router router;
    RouterPlannedStmt pstmt;
    pstmt.rtable.push_back(mk_rte(300, RouterRTEKind::RTE_SUBQUERY,
                                  RouterRelKind::RELKIND_RELATION));
    RouterQueryDesc qd{RouterCmdType::CMD_SELECT, &pstmt};
    bool rewrote = router.rewrite_if_hot(&qd, &reg);
    CHECK(rewrote == false);
    CHECK(pstmt.rtable[0].relid == 300);  // unchanged
}

// ---- T5: RTE_JOIN -> skipped -----------------------------------------
static void t5_join_rte_skipped() {
    TableRegistry reg;
    reg.add_or_replace_record(mk_rec(400, 850, MirrorState::HOT));

    Router router;
    RouterPlannedStmt pstmt;
    pstmt.rtable.push_back(mk_rte(400, RouterRTEKind::RTE_JOIN,
                                  RouterRelKind::RELKIND_RELATION));
    RouterQueryDesc qd{RouterCmdType::CMD_SELECT, &pstmt};
    bool rewrote = router.rewrite_if_hot(&qd, &reg);
    CHECK(rewrote == false);
    CHECK(pstmt.rtable[0].relid == 400);  // unchanged
}

// ---- T6: RELKIND_VIEW (view rte) -> skipped --------------------------
static void t6_view_relkind_skipped() {
    TableRegistry reg;
    reg.add_or_replace_record(mk_rec(500, 950, MirrorState::HOT));

    Router router;
    RouterPlannedStmt pstmt;
    pstmt.rtable.push_back(mk_rte(500, RouterRTEKind::RTE_RELATION,
                                  RouterRelKind::RELKIND_VIEW));
    RouterQueryDesc qd{RouterCmdType::CMD_SELECT, &pstmt};
    bool rewrote = router.rewrite_if_hot(&qd, &reg);
    CHECK(rewrote == false);
    CHECK(pstmt.rtable[0].relid == 500);  // unchanged
}

// ---- T7: RELKIND_FOREIGN_TABLE (mirror-as-source) -> skipped ---------
// Hypothetical: a query that joins source-to-mirror-as-source-table.
// The router should NOT rewrite the mirror-as-source; rewriting
// would create a self-referential ForeignScan loop.
static void t7_foreign_table_relkind_skipped() {
    TableRegistry reg;
    reg.add_or_replace_record(mk_rec(600, 960, MirrorState::HOT));

    Router router;
    RouterPlannedStmt pstmt;
    pstmt.rtable.push_back(mk_rte(600, RouterRTEKind::RTE_RELATION,
                                  RouterRelKind::RELKIND_FOREIGN_TABLE));
    RouterQueryDesc qd{RouterCmdType::CMD_SELECT, &pstmt};
    bool rewrote = router.rewrite_if_hot(&qd, &reg);
    CHECK(rewrote == false);
    CHECK(pstmt.rtable[0].relid == 600);  // unchanged
}

// ---- T8: state == COLD -> skipped ------------------------------------
static void t8_cold_state_skipped() {
    TableRegistry reg;
    reg.add_or_replace_record(mk_rec(700, 970, MirrorState::COLD));

    Router router;
    RouterPlannedStmt pstmt;
    pstmt.rtable.push_back(mk_rte(700, RouterRTEKind::RTE_RELATION,
                                  RouterRelKind::RELKIND_RELATION));
    RouterQueryDesc qd{RouterCmdType::CMD_SELECT, &pstmt};
    bool rewrote = router.rewrite_if_hot(&qd, &reg);
    CHECK(rewrote == false);
    CHECK(pstmt.rtable[0].relid == 700);  // unchanged
}

// ---- T9: state == RESYNC -> skipped ----------------------------------
// Per f008_resync_safety_for_f009.md and the M3 spec, the router
// must NOT rewrite to a RESYNC mirror (which may be mid-rebuild
// and locked). Defence-in-depth: even if has_mirror() returns true,
// state != HOT means skip.
static void t9_resync_state_skipped() {
    TableRegistry reg;
    reg.add_or_replace_record(mk_rec(800, 980, MirrorState::RESYNC));

    Router router;
    RouterPlannedStmt pstmt;
    pstmt.rtable.push_back(mk_rte(800, RouterRTEKind::RTE_RELATION,
                                  RouterRelKind::RELKIND_RELATION));
    RouterQueryDesc qd{RouterCmdType::CMD_SELECT, &pstmt};
    bool rewrote = router.rewrite_if_hot(&qd, &reg);
    CHECK(rewrote == false);
    CHECK(pstmt.rtable[0].relid == 800);  // unchanged
}

// ---- T10: state == HOT but mirror_oid == kInvalidOid -> skipped -----
// Defensive: a transient state where the registry has a HOT record
// but the mirror OID hasn't been assigned yet. Skip and pass-through.
static void t10_hot_but_invalid_mirror_oid() {
    TableRegistry reg;
    reg.add_or_replace_record(mk_rec(900, kInvalidOid, MirrorState::HOT));

    Router router;
    RouterPlannedStmt pstmt;
    pstmt.rtable.push_back(mk_rte(900, RouterRTEKind::RTE_RELATION,
                                  RouterRelKind::RELKIND_RELATION));
    RouterQueryDesc qd{RouterCmdType::CMD_SELECT, &pstmt};
    bool rewrote = router.rewrite_if_hot(&qd, &reg);
    CHECK(rewrote == false);
    CHECK(pstmt.rtable[0].relid == 900);  // unchanged
}

// ---- T11: mixed rtable -----------------------------------------------
// Per M3 spec §M3 阶段集成测试门限 + F010 step description: 5 entries
// (1 RELATION hit + 1 RELATION miss + 1 SUBQUERY + 1 JOIN + 1 view);
// only the hit is rewritten; returns true.
static void t11_mixed_rtable_only_hit_rewritten() {
    TableRegistry reg;
    reg.add_or_replace_record(mk_rec(1000, 5000, MirrorState::HOT));

    Router router;
    RouterPlannedStmt pstmt;
    // 1. RELATION hit (oid=1000, expected rewritten to 5000)
    pstmt.rtable.push_back(mk_rte(1000, RouterRTEKind::RTE_RELATION,
                                  RouterRelKind::RELKIND_RELATION));
    // 2. RELATION miss (oid=2000, not in registry)
    pstmt.rtable.push_back(mk_rte(2000, RouterRTEKind::RTE_RELATION,
                                  RouterRelKind::RELKIND_RELATION));
    // 3. SUBQUERY (oid=3000, not relevant)
    pstmt.rtable.push_back(mk_rte(3000, RouterRTEKind::RTE_SUBQUERY,
                                  RouterRelKind::RELKIND_RELATION));
    // 4. JOIN (oid=4000, not relevant)
    pstmt.rtable.push_back(mk_rte(4000, RouterRTEKind::RTE_JOIN,
                                  RouterRelKind::RELKIND_RELATION));
    // 5. view (oid=5000, not relevant)
    pstmt.rtable.push_back(mk_rte(5000, RouterRTEKind::RTE_RELATION,
                                  RouterRelKind::RELKIND_VIEW));

    RouterQueryDesc qd{RouterCmdType::CMD_SELECT, &pstmt};
    bool rewrote = router.rewrite_if_hot(&qd, &reg);
    CHECK(rewrote == true);
    CHECK(pstmt.rtable[0].relid == 5000);  // rewritten to mirror_oid
    CHECK(pstmt.rtable[1].relid == 2000);  // unchanged (not in registry)
    CHECK(pstmt.rtable[2].relid == 3000);  // unchanged (SUBQUERY)
    CHECK(pstmt.rtable[3].relid == 4000);  // unchanged (JOIN)
    CHECK(pstmt.rtable[4].relid == 5000);  // unchanged (VIEW)
}

// ---- T12: rtable.size() == 1024 (boundary) ---------------------------
// 1024 is exactly kMaxRtableSizeForRewrite; the spec says "> 1024"
// rejects, so 1024 is still allowed.
static void t12_rtable_size_at_boundary_allowed() {
    TableRegistry reg;
    reg.add_or_replace_record(mk_rec(7777, 8888, MirrorState::HOT));

    Router router;
    RouterPlannedStmt pstmt;
    // First 1023 are misses (oid=1..1023); the 1024th is a hit.
    for (int i = 1; i <= 1023; ++i) {
        pstmt.rtable.push_back(mk_rte(static_cast<oid_t>(i),
                                      RouterRTEKind::RTE_RELATION,
                                      RouterRelKind::RELKIND_RELATION));
    }
    pstmt.rtable.push_back(mk_rte(7777, RouterRTEKind::RTE_RELATION,
                                  RouterRelKind::RELKIND_RELATION));
    CHECK(static_cast<int>(pstmt.rtable.size()) == kMaxRtableSizeForRewrite);

    RouterQueryDesc qd{RouterCmdType::CMD_SELECT, &pstmt};
    bool rewrote = router.rewrite_if_hot(&qd, &reg);
    CHECK(rewrote == true);
    CHECK(pstmt.rtable[1023].relid == 8888);  // the hit
}

// ---- T13: rtable.size() == 1025 (boundary) ---------------------------
// 1025 > 1024: pass-through, no rewrite. The whole query is skipped.
static void t13_rtable_size_above_boundary_rejected() {
    TableRegistry reg;
    reg.add_or_replace_record(mk_rec(7777, 8888, MirrorState::HOT));

    Router router;
    RouterPlannedStmt pstmt;
    // 1024 misses (oid=1..1024) plus 1 hit (oid=7777) at index 1024
    // = 1025 entries total. The hit IS in the rtable, but the
    // size-bound check fires first and the whole query is skipped.
    for (int i = 1; i <= 1024; ++i) {
        pstmt.rtable.push_back(mk_rte(static_cast<oid_t>(i),
                                      RouterRTEKind::RTE_RELATION,
                                      RouterRelKind::RELKIND_RELATION));
    }
    pstmt.rtable.push_back(mk_rte(7777, RouterRTEKind::RTE_RELATION,
                                  RouterRelKind::RELKIND_RELATION));
    CHECK(static_cast<int>(pstmt.rtable.size()) ==
          kMaxRtableSizeForRewrite + 1);

    RouterQueryDesc qd{RouterCmdType::CMD_SELECT, &pstmt};
    bool rewrote = router.rewrite_if_hot(&qd, &reg);
    CHECK(rewrote == false);
    // The hit (oid=7777, at index 1024) must still be unchanged
    // because the size gate short-circuited before the rtable walk.
    CHECK(pstmt.rtable[1024].relid == 7777);
    // And the misses are unchanged.
    CHECK(pstmt.rtable[0].relid == 1);
    CHECK(pstmt.rtable[1023].relid == 1024);
}

// ---- T14: qd == nullptr -> false -------------------------------------
static void t14_null_qd() {
    TableRegistry reg;
    Router router;
    bool rewrote = router.rewrite_if_hot(nullptr, &reg);
    CHECK(rewrote == false);
}

// ---- T15: reg == nullptr -> false ------------------------------------
static void t15_null_reg() {
    Router router;
    RouterPlannedStmt pstmt;
    pstmt.rtable.push_back(mk_rte(100, RouterRTEKind::RTE_RELATION,
                                  RouterRelKind::RELKIND_RELATION));
    RouterQueryDesc qd{RouterCmdType::CMD_SELECT, &pstmt};
    bool rewrote = router.rewrite_if_hot(&qd, nullptr);
    CHECK(rewrote == false);
    CHECK(pstmt.rtable[0].relid == 100);  // unchanged
}

// ---- T16: qd->plannedstmt == nullptr -> false ------------------------
static void t16_null_plannedstmt() {
    TableRegistry reg;
    Router router;
    RouterQueryDesc qd{RouterCmdType::CMD_SELECT, nullptr};
    bool rewrote = router.rewrite_if_hot(&qd, &reg);
    CHECK(rewrote == false);
}

// ---- T17: eref_alias_len sentinel is preserved -----------------------
// The algorithm must touch only relid. The eref_alias_len sentinel
// (set to 7 in mk_rte) is here to assert that.
static void t17_only_relid_mutated() {
    TableRegistry reg;
    reg.add_or_replace_record(mk_rec(100, 900, MirrorState::HOT));

    Router router;
    RouterPlannedStmt pstmt;
    pstmt.rtable.push_back(mk_rte(100, RouterRTEKind::RTE_RELATION,
                                  RouterRelKind::RELKIND_RELATION,
                                  /*eref_sentinel=*/42));
    RouterQueryDesc qd{RouterCmdType::CMD_SELECT, &pstmt};
    bool rewrote = router.rewrite_if_hot(&qd, &reg);
    CHECK(rewrote == true);
    CHECK(pstmt.rtable[0].relid == 900);                 // rewritten
    CHECK(pstmt.rtable[0].eref_alias_len == 42);         // preserved
    CHECK(pstmt.rtable[0].rtekind == RouterRTEKind::RTE_RELATION);  // preserved
    CHECK(pstmt.rtable[0].relkind == RouterRelKind::RELKIND_RELATION);  // preserved
}

// ---- T18: rewritten relid exactly equals rec->mirror_oid -------------
// Defensive: no off-by-one or truncation in the relid copy.
static void t18_rewritten_relid_matches_mirror_oid() {
    TableRegistry reg;
    // Use a "random" mirror_oid to catch truncation bugs.
    reg.add_or_replace_record(mk_rec(12345, 0xDEADBEEFu, MirrorState::HOT));

    Router router;
    RouterPlannedStmt pstmt;
    pstmt.rtable.push_back(mk_rte(12345, RouterRTEKind::RTE_RELATION,
                                  RouterRelKind::RELKIND_RELATION));
    RouterQueryDesc qd{RouterCmdType::CMD_SELECT, &pstmt};
    bool rewrote = router.rewrite_if_hot(&qd, &reg);
    CHECK(rewrote == true);
    CHECK(pstmt.rtable[0].relid == 0xDEADBEEFu);
}

// ---- T20: CMD_INSERT -> not rewritten --------------------------------
// Per JSON F010 step description: "CMD_INSERT 跳过". The spec §设计决定
// says M2's trigger path handles DML; the router must NOT rewrite
// INSERT/UPDATE/DELETE RTEs (rewriting would put the trigger on the
// mirror, breaking mirror consistency).
static void t20_cmd_insert_not_rewritten() {
    TableRegistry reg;
    reg.add_or_replace_record(mk_rec(1100, 5500, MirrorState::HOT));

    Router router;
    RouterPlannedStmt pstmt;
    pstmt.rtable.push_back(mk_rte(1100, RouterRTEKind::RTE_RELATION,
                                  RouterRelKind::RELKIND_RELATION));
    // Note: operation is CMD_INSERT, not CMD_SELECT.
    RouterQueryDesc qd{RouterCmdType::CMD_INSERT, &pstmt};
    bool rewrote = router.rewrite_if_hot(&qd, &reg);
    CHECK(rewrote == false);
    CHECK(pstmt.rtable[0].relid == 1100);  // unchanged
}

// ---- T21: CMD_UPDATE -> not rewritten --------------------------------
static void t21_cmd_update_not_rewritten() {
    TableRegistry reg;
    reg.add_or_replace_record(mk_rec(1200, 5600, MirrorState::HOT));

    Router router;
    RouterPlannedStmt pstmt;
    pstmt.rtable.push_back(mk_rte(1200, RouterRTEKind::RTE_RELATION,
                                  RouterRelKind::RELKIND_RELATION));
    RouterQueryDesc qd{RouterCmdType::CMD_UPDATE, &pstmt};
    bool rewrote = router.rewrite_if_hot(&qd, &reg);
    CHECK(rewrote == false);
    CHECK(pstmt.rtable[0].relid == 1200);  // unchanged
}

// ---- T22: CMD_DELETE -> not rewritten --------------------------------
static void t22_cmd_delete_not_rewritten() {
    TableRegistry reg;
    reg.add_or_replace_record(mk_rec(1300, 5700, MirrorState::HOT));

    Router router;
    RouterPlannedStmt pstmt;
    pstmt.rtable.push_back(mk_rte(1300, RouterRTEKind::RTE_RELATION,
                                  RouterRelKind::RELKIND_RELATION));
    RouterQueryDesc qd{RouterCmdType::CMD_DELETE, &pstmt};
    bool rewrote = router.rewrite_if_hot(&qd, &reg);
    CHECK(rewrote == false);
    CHECK(pstmt.rtable[0].relid == 1300);  // unchanged
}

// ---- T19: spec-pinned constants present -----------------------------
static void t19_constants_present() {
    CHECK(kMaxRtableSizeForRewrite == 1024);
    CHECK(kOperationSelect        == 1);  // CMD_SELECT in openGauss
    CHECK(kInvalidOid             == 0);
    CHECK(static_cast<int>(RouterRTEKind::RTE_RELATION) == 0);
    CHECK(static_cast<int>(RouterCmdType::CMD_SELECT)  == 1);
    CHECK(static_cast<int>(RouterRelKind::RELKIND_RELATION) == 'r');
    CHECK(static_cast<int>(RouterRelKind::RELKIND_VIEW)     == 'v');
    CHECK(static_cast<int>(RouterRelKind::RELKIND_FOREIGN_TABLE) == 'f');
}

int main() {
    t1_empty_rtable();
    t2_hot_rel_relation_rewritten();
    t3_unknown_source_passthrough();
    t4_subquery_rte_skipped();
    t5_join_rte_skipped();
    t6_view_relkind_skipped();
    t7_foreign_table_relkind_skipped();
    t8_cold_state_skipped();
    t9_resync_state_skipped();
    t10_hot_but_invalid_mirror_oid();
    t11_mixed_rtable_only_hit_rewritten();
    t12_rtable_size_at_boundary_allowed();
    t13_rtable_size_above_boundary_rejected();
    t14_null_qd();
    t15_null_reg();
    t16_null_plannedstmt();
    t17_only_relid_mutated();
    t18_rewritten_relid_matches_mirror_oid();
    t19_constants_present();
    t20_cmd_insert_not_rewritten();
    t21_cmd_update_not_rewritten();
    t22_cmd_delete_not_rewritten();
    std::printf("test_router (F010): %d passed, %d failed\n",
                g_passed, g_failed);
    return g_failed == 0 ? 0 : 1;
}
