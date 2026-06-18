// test/unit/test_types.cpp
// F001 unit tests for MirrorState / MirrorAction / MirrorRecord /
// ActionLogEntry, plus spec-pinned constants. Bare g++; no postgres.h.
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

// ---- MirrorState enum ---------------------------------------------------

static void test_mirror_state_count() {
    CHECK(kMirrorStateCount == 6);  // F018: REPOPULATE added
}

static void test_mirror_state_values() {
    CHECK(static_cast<uint8_t>(MirrorState::UNKNOWN)  == 0);
    CHECK(static_cast<uint8_t>(MirrorState::COLD)     == 1);
    CHECK(static_cast<uint8_t>(MirrorState::HOT)      == 2);
    CHECK(static_cast<uint8_t>(MirrorState::RESYNC)   == 3);
    CHECK(static_cast<uint8_t>(MirrorState::COOLDOWN) == 4);
}

static void test_mirror_state_initial_is_unknown() {
    CHECK(kStateMachineInitialState == MirrorState::UNKNOWN);
}

// ---- MirrorAction enum --------------------------------------------------

static void test_mirror_action_count() {
    CHECK(kMirrorActionCount == 5);  // F018: REPOPULATE added
}

static void test_mirror_action_values() {
    CHECK(static_cast<uint8_t>(MirrorAction::PROMOTE) == 0);
    CHECK(static_cast<uint8_t>(MirrorAction::REFRESH) == 1);
    CHECK(static_cast<uint8_t>(MirrorAction::DEMOTE)  == 2);
    CHECK(static_cast<uint8_t>(MirrorAction::NOOP)    == 3);
}

// ---- Log level constant -------------------------------------------------

static void test_log_level_warning_default() {
    CHECK(kLogLevelWarning == 2);
}

// ---- ActionLogEntry layout ---------------------------------------------

static void test_action_log_entry_size() {
    // ABI pin: 88 bytes on GCC 10.3 (openGauss bundled toolchain).
    CHECK(sizeof(ActionLogEntry) == 88);
}

static void test_action_log_entry_ts_field_offset() {
    ActionLogEntry e{};
    CHECK(reinterpret_cast<char*>(&e.ts) - reinterpret_cast<char*>(&e) == 0);
}

static void test_action_log_entry_note_field_writable() {
    ActionLogEntry e{};
    const char* msg = "promote ok";
    std::strncpy(e.note, msg, sizeof(e.note));
    CHECK(std::strcmp(e.note, msg) == 0);
}

// ---- MirrorRecord layout ------------------------------------------------

static void test_mirror_record_size() {
    // ABI pin: 112 bytes on GCC 10.3.
    CHECK(sizeof(MirrorRecord) == 112);
}

static void test_mirror_record_field_offsets() {
    MirrorRecord r{};
    CHECK(reinterpret_cast<char*>(&r.source_oid)        - reinterpret_cast<char*>(&r) ==  0);
    CHECK(reinterpret_cast<char*>(&r.mirror_oid)        - reinterpret_cast<char*>(&r) ==  4);
    CHECK(reinterpret_cast<char*>(&r.state)             - reinterpret_cast<char*>(&r) ==  8);
    CHECK(reinterpret_cast<char*>(&r.last_promote_us)   - reinterpret_cast<char*>(&r) == 16);
    CHECK(reinterpret_cast<char*>(&r.expire_us)         - reinterpret_cast<char*>(&r) == 24);
    CHECK(reinterpret_cast<char*>(&r.cooldown_until_us) - reinterpret_cast<char*>(&r) == 32);
    CHECK(reinterpret_cast<char*>(&r.last_errcode)      - reinterpret_cast<char*>(&r) == 40);
    CHECK(reinterpret_cast<char*>(&r.mirror_name)       - reinterpret_cast<char*>(&r) == 44);
}

static void test_mirror_record_mirror_name_capacity() {
    // openGauss NAMEDATALEN = 64
    CHECK(sizeof(MirrorRecord::mirror_name) == 64);
}

// ---- shmem region name --------------------------------------------------

static void test_shmem_region_name_locked() {
    CHECK(std::strcmp(kShmemRegionName, "timeflux_predictor_shmem") == 0);
}

static void test_mirror_name_suffix_default() {
    CHECK(std::strcmp(kDefaultMirrorNameSuffix, "__mot_mirror") == 0);
}

int main() {
    test_mirror_state_count();
    test_mirror_state_values();
    test_mirror_state_initial_is_unknown();
    test_mirror_action_count();
    test_mirror_action_values();
    test_log_level_warning_default();
    test_action_log_entry_size();
    test_action_log_entry_ts_field_offset();
    test_action_log_entry_note_field_writable();
    test_mirror_record_size();
    test_mirror_record_field_offsets();
    test_mirror_record_mirror_name_capacity();
    test_shmem_region_name_locked();
    test_mirror_name_suffix_default();

    std::printf("Types: %d passed, %d failed\n", g_passed, g_failed);
    return g_failed == 0 ? 0 : 1;
}
