// test/unit/test_guc.cpp
// F001 unit tests for check predicates and read_guc_snapshot(). Bare g++.
#include "timeflux_mot_guc.hpp"

#include <cstdio>
#include <cstring>
#include <limits>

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

// ---- check_unit_interval -----------------------------------------------

static void test_unit_interval_accepts_strictly_inside() {
    double v = 0.3;
    CHECK(check_unit_interval(&v) == true);
}

static void test_unit_interval_rejects_zero() {
    double v = 0.0;
    CHECK(check_unit_interval(&v) == false);
}

static void test_unit_interval_rejects_one() {
    double v = 1.0;
    CHECK(check_unit_interval(&v) == false);
}

static void test_unit_interval_rejects_negative() {
    double v = -0.1;
    CHECK(check_unit_interval(&v) == false);
}

static void test_unit_interval_rejects_above_one() {
    double v = 1.5;
    CHECK(check_unit_interval(&v) == false);
}

static void test_unit_interval_rejects_nan() {
    double v = std::numeric_limits<double>::quiet_NaN();
    CHECK(check_unit_interval(&v) == false);
}

static void test_unit_interval_rejects_nullptr() {
    CHECK(check_unit_interval(nullptr) == false);
}

// ---- check_positive_double ---------------------------------------------

static void test_positive_double_accepts_strictly_positive() {
    double v = 0.85;  // guc_resource_mot_soft_limit_pct default
    CHECK(check_positive_double(&v) == true);
}

static void test_positive_double_rejects_zero() {
    double v = 0.0;
    CHECK(check_positive_double(&v) == false);
}

static void test_positive_double_rejects_negative() {
    double v = -0.1;
    CHECK(check_positive_double(&v) == false);
}

static void test_positive_double_rejects_nullptr() {
    CHECK(check_positive_double(nullptr) == false);
}

// ---- check_positive_int ------------------------------------------------

static void test_positive_int_accepts_strictly_positive() {
    int v = 32;  // guc_resource_max_mirrors default
    CHECK(check_positive_int(&v) == true);
}

static void test_positive_int_rejects_zero() {
    int v = 0;
    CHECK(check_positive_int(&v) == false);
}

static void test_positive_int_rejects_negative() {
    int v = -1;
    CHECK(check_positive_int(&v) == false);
}

static void test_positive_int_rejects_nullptr() {
    CHECK(check_positive_int(nullptr) == false);
}

// ---- read_guc_snapshot default values ----------------------------------

static void test_snapshot_reflects_default_values() {
    // The string GUCs are owned by openGauss at runtime (char* allocated
    // by DefineCustomStringVariable). In the unit test we point them at
    // literal defaults so the snapshot can copy the pointers.
    const char* saved_suffix   = guc_mirror_name_suffix;
    const char* saved_ns       = guc_mirror_namespace;
    guc_mirror_name_suffix = const_cast<char*>("__mot_mirror");
    guc_mirror_namespace   = const_cast<char*>("");

    GucSnapshot s = read_guc_snapshot();
    CHECK(s.enabled                      == true);
    CHECK(s.log_level                    == 2);
    CHECK(s.tick_interval_ms             == 60000);
    CHECK(s.heat_promote_threshold       == 0.1);
    CHECK(s.heat_idle_threshold          == 0.001);
    CHECK(s.ttl_safety_margin_min        == 5);
    CHECK(s.resource_max_mirrors         == 32);
    CHECK(s.resource_mot_soft_limit_pct  == 0.85);
    CHECK(s.schema_sync_enabled          == true);
    CHECK(s.write_fanout_enabled         == true);
    CHECK(s.read_routing_enabled         == true);
    CHECK(s.trigger_failure_mode         == 0);
    CHECK(s.cooldown_after_failure_s     == 300);
    CHECK(s.cooldown_max_failures        == 5);
    CHECK(std::strcmp(s.mirror_name_suffix, "__mot_mirror") == 0);
    CHECK(std::strcmp(s.mirror_namespace, "") == 0);
    CHECK(s.mirror_index_strategy        == 0);
    CHECK(s.mirror_fillfactor            == 100);
    CHECK(s.monitor_sample_period_s      == 60);
    CHECK(s.stale_fallback_off_s         == 900);
    CHECK(s.dry_run                      == false);

    guc_mirror_name_suffix = const_cast<char*>(saved_suffix);
    guc_mirror_namespace   = const_cast<char*>(saved_ns);
}

static void test_snapshot_reflects_latest_storage_values() {
    // Save & restore to avoid leaking state into other tests.
    const bool   saved_enabled       = guc_enabled;
    const int    saved_log_level     = guc_log_level;
    const int    saved_max_mirrors   = guc_resource_max_mirrors;

    guc_enabled             = false;
    guc_log_level           = 3;
    guc_resource_max_mirrors = 8;

    GucSnapshot s = read_guc_snapshot();
    CHECK(s.enabled              == false);
    CHECK(s.log_level            == 3);
    CHECK(s.resource_max_mirrors == 8);

    guc_enabled             = saved_enabled;
    guc_log_level           = saved_log_level;
    guc_resource_max_mirrors = saved_max_mirrors;
}

static void test_snapshot_string_field_round_trip() {
    const char* custom = "alt_suffix_42";
    // guc_mirror_name_suffix is a char* owned by us in the unit test
    // (openGauss would normally own it at runtime via DefineCustomStringVariable).
    char* saved = guc_mirror_name_suffix;
    guc_mirror_name_suffix = const_cast<char*>(custom);

    GucSnapshot s = read_guc_snapshot();
    CHECK(std::strcmp(s.mirror_name_suffix, custom) == 0);

    // Restore prior storage.
    guc_mirror_name_suffix = saved;
}

int main() {
    test_unit_interval_accepts_strictly_inside();
    test_unit_interval_rejects_zero();
    test_unit_interval_rejects_one();
    test_unit_interval_rejects_negative();
    test_unit_interval_rejects_above_one();
    test_unit_interval_rejects_nan();
    test_unit_interval_rejects_nullptr();

    test_positive_double_accepts_strictly_positive();
    test_positive_double_rejects_zero();
    test_positive_double_rejects_negative();
    test_positive_double_rejects_nullptr();

    test_positive_int_accepts_strictly_positive();
    test_positive_int_rejects_zero();
    test_positive_int_rejects_negative();
    test_positive_int_rejects_nullptr();

    test_snapshot_reflects_default_values();
    test_snapshot_reflects_latest_storage_values();
    test_snapshot_string_field_round_trip();

    std::printf("GUC: %d passed, %d failed\n", g_passed, g_failed);
    return g_failed == 0 ? 0 : 1;
}
