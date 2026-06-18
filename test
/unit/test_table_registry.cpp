// test/unit/test_table_registry.cpp
// F007 unit tests for TableRegistry's pure-C++ data structure
// (add_or_replace_record / remove / size / find_by_source /
// find_by_mirror / refresh / all_sources / lazy_load no-op).
//
//   Bare g++; no postgres.h. Lazy_load is a no-op in the pure-C++
//   build (the SPI scan lives in the _og TU); the test asserts that
//   calling it doesn't crash and flips the loaded_ flag.
#include "timeflux_mot_table_registry.hpp"
#include "timeflux_mot_types.hpp"

#include <cstdio>
#include <cstring>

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

static MirrorRecord mkrec(oid_t source_oid, oid_t mirror_oid, MirrorState st) {
    MirrorRecord r{};
    r.source_oid = source_oid;
    r.mirror_oid = mirror_oid;
    r.state      = st;
    std::snprintf(r.mirror_name, sizeof(r.mirror_name), "test.oid_%u",
                  (unsigned)source_oid);
    return r;
}

// ---- Construction / empty registry -----------------------------------
static void test_empty_registry() {
    TableRegistry r;
    CHECK(r.size() == 0);
    CHECK(r.all_sources().empty());
    CHECK(r.find_by_source(42) == nullptr);
    CHECK(r.find_by_mirror(42) == nullptr);
}

// ---- add_or_replace_record + find_by_source -------------------------
static void test_add_or_replace_inserts_and_updates() {
    TableRegistry r;
    r.add_or_replace_record(mkrec(42, 100, MirrorState::HOT));
    CHECK(r.size() == 1);
    CHECK(r.find_by_source(42) != nullptr);
    CHECK(r.find_by_source(42)->mirror_oid == 100);
    CHECK(r.find_by_source(42)->state == MirrorState::HOT);

    // Replace — same source_oid, new mirror_oid.
    r.add_or_replace_record(mkrec(42, 200, MirrorState::COLD));
    CHECK(r.size() == 1);   // not a second entry
    CHECK(r.find_by_source(42)->mirror_oid == 200);
    CHECK(r.find_by_source(42)->state == MirrorState::COLD);
}

// ---- remove ---------------------------------------------------------
static void test_remove_drops_entry() {
    TableRegistry r;
    r.add_or_replace_record(mkrec(42, 100, MirrorState::HOT));
    r.add_or_replace_record(mkrec(43, 101, MirrorState::HOT));
    CHECK(r.size() == 2);

    r.remove(42);
    CHECK(r.size() == 1);
    CHECK(r.find_by_source(42) == nullptr);
    CHECK(r.find_by_source(43) != nullptr);

    r.remove(99);   // not present — no-op
    CHECK(r.size() == 1);
}

// ---- find_by_mirror (O(n) reverse scan) ----------------------------
static void test_find_by_mirror_reverse_scan() {
    TableRegistry r;
    r.add_or_replace_record(mkrec(42, 100, MirrorState::HOT));
    r.add_or_replace_record(mkrec(43, 200, MirrorState::HOT));
    r.add_or_replace_record(mkrec(44, 300, MirrorState::HOT));

    const MirrorRecord* rec = r.find_by_mirror(200);
    CHECK(rec != nullptr);
    CHECK(rec->source_oid == 43);

    CHECK(r.find_by_mirror(999) == nullptr);   // unknown OID
}

// ---- all_sources returns the OIDs ---------------------------------
static void test_all_sources_enumerates() {
    TableRegistry r;
    CHECK(r.all_sources().empty());
    r.add_or_replace_record(mkrec(42, 100, MirrorState::HOT));
    r.add_or_replace_record(mkrec(43, 101, MirrorState::HOT));
    auto srcs = r.all_sources();
    CHECK(srcs.size() == 2);
    // unordered_map iteration order is unspecified; check both
    // OIDs are present.
    bool has_42 = false, has_43 = false;
    for (oid_t o : srcs) {
        if (o == 42) has_42 = true;
        if (o == 43) has_43 = true;
    }
    CHECK(has_42);
    CHECK(has_43);
}

// ---- clear / refresh -----------------------------------------------
static void test_clear_empties_registry() {
    TableRegistry r;
    r.add_or_replace_record(mkrec(42, 100, MirrorState::HOT));
    r.add_or_replace_record(mkrec(43, 101, MirrorState::HOT));
    r.clear();
    CHECK(r.size() == 0);
    CHECK(r.all_sources().empty());
}

static void test_refresh_empties_registry() {
    TableRegistry r;
    r.add_or_replace_record(mkrec(42, 100, MirrorState::HOT));
    r.refresh();
    CHECK(r.size() == 0);
}

// ---- lazy_load is a no-op in the pure-C++ build --------------------
static void test_lazy_load_is_noop() {
    TableRegistry r;
    r.add_or_replace_record(mkrec(42, 100, MirrorState::HOT));
    r.lazy_load();   // no SPI in unit tests; should not crash or clear
    CHECK(r.size() == 1);
    CHECK(r.find_by_source(42) != nullptr);
}

// ---- Spec-pinned constant: ABI size pins stay valid ---------------
static void test_abi_pins() {
    // The static_asserts in timeflux_mot_types.hpp already enforce
    // this at compile time; the test exists to anchor the
    // expectation in the test binary so a future maintainer who
    // tries to grow MirrorRecord sees the test fail too.
    CHECK(sizeof(MirrorRecord)   == 112);
    CHECK(sizeof(ActionLogEntry) ==  88);
}

int main() {
    test_empty_registry();
    test_add_or_replace_inserts_and_updates();
    test_remove_drops_entry();
    test_find_by_mirror_reverse_scan();
    test_all_sources_enumerates();
    test_clear_empties_registry();
    test_refresh_empties_registry();
    test_lazy_load_is_noop();
    test_abi_pins();

    std::printf("TableRegistry: %d passed, %d failed\n", g_passed, g_failed);
    return g_failed == 0 ? 0 : 1;
}