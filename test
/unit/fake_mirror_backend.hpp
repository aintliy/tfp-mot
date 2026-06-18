// test/unit/fake_mirror_backend.hpp
// In-memory IMirrorBackend implementation for unit tests.
// Header-only so each test TU instantiates its own copy (no link-time
// ODR concerns; no .cpp needed because the class has no static state).
//
// Schema storage: std::map<oid_t, std::vector<ColumnDef>> seeded via
// set_source_columns() before the test exercises create_mirror().
//
// Failure injection: each of the three mutating methods has a paired
// inject_<verb>_failure() setter. Once injected, the next call to that
// verb throws MirrorBackendError with the injected sqlstate + msg
// (create/drop) or returns false (resync). clear_failures() resets all.
//
// Counters: create_count() / drop_count() / resync_count() expose how
// many times each verb has been called, so tests can assert "promote
// fires exactly one create_mirror() per tick" (F007).
#pragma once

#include "timeflux_mot_mirror_backend.hpp"

#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace timeflux::mot::test {

class FakeMirrorBackend : public IMirrorBackend {
public:
    FakeMirrorBackend() = default;
    ~FakeMirrorBackend() override = default;

    // ---- Test-helper seeding -------------------------------------------
    // Seed the schema that get_source_columns() will return for source_oid.
    // Tests call this before invoking create_mirror() / resync_mirror()
    // so the fake mirrors what SpiMirrorBackend would have read from
    // pg_attribute.
    void set_source_columns(oid_t source_oid, std::vector<ColumnDef> cols) {
        schemas_[source_oid] = std::move(cols);
    }

    // ---- Test-helper failure injection ---------------------------------
    // Inject a sqlstate + message that the NEXT call to create_mirror()
    // will throw as MirrorBackendError. After firing once, the injected
    // state is consumed (one-shot) so the test can observe both
    // "failure -> recovery" paths.
    void inject_create_failure(int sqlstate, std::string msg) {
        create_fail_sqlstate_ = sqlstate;
        std::strncpy(create_fail_msg_, msg.c_str(), sizeof(create_fail_msg_) - 1);
        create_fail_msg_[sizeof(create_fail_msg_) - 1] = '\0';
    }
    void inject_drop_failure(int sqlstate, std::string msg) {
        drop_fail_sqlstate_ = sqlstate;
        std::strncpy(drop_fail_msg_, msg.c_str(), sizeof(drop_fail_msg_) - 1);
        drop_fail_msg_[sizeof(drop_fail_msg_) - 1] = '\0';
    }
    // resync_mirror returns the new mirror OID; 0 means failure.
    // Injection flips the return value to 0. The error is reflected
    // via resync_fail_sqlstate_ for tests that want to assert on it
    // (the MirrorManager's record_failure() path will read this in F007).
    void inject_resync_failure(int sqlstate) {
        resync_fail_sqlstate_ = sqlstate;
    }
    void clear_failures() {
        create_fail_sqlstate_     = 0;
        drop_fail_sqlstate_      = 0;
        resync_fail_sqlstate_    = 0;
        repopulate_fail_sqlstate_ = 0;
        create_fail_msg_[0]      = '\0';
        drop_fail_msg_[0]       = '\0';
        repopulate_fail_msg_[0]  = '\0';
    }

    // ---- Test-helper introspection -------------------------------------
    int  create_count() const { return create_count_; }
    int  drop_count()   const { return drop_count_; }
    int  resync_count() const { return resync_count_; }
    oid_t last_mirror_oid() const { return last_mirror_oid_; }
    bool has_mirror(oid_t mirror_oid) const {
        return mirrors_.find(mirror_oid) != mirrors_.end();
    }
    int  resync_fail_sqlstate() const { return resync_fail_sqlstate_; }
    int  create_fail_sqlstate() const { return create_fail_sqlstate_; }
    int  drop_fail_sqlstate()   const { return drop_fail_sqlstate_; }

    // F018: per-mirror stored row count. Tests seed via
    // set_mirror_row_count(mirror_oid, n). The repopulate method
    // increments the row count by the injected per-call delta.
    void set_mirror_row_count(oid_t mirror_oid, int64_t n) {
        mirror_row_counts_[mirror_oid] = n;
    }
    int64_t mirror_row_count_of(oid_t mirror_oid) const {
        auto it = mirror_row_counts_.find(mirror_oid);
        if (it == mirror_row_counts_.end()) return 0;
        return it->second;
    }
    void inject_repopulate_failure(int sqlstate, std::string msg) {
        repopulate_fail_sqlstate_ = sqlstate;
        std::strncpy(repopulate_fail_msg_, msg.c_str(),
                     sizeof(repopulate_fail_msg_) - 1);
        repopulate_fail_msg_[sizeof(repopulate_fail_msg_) - 1] = '\0';
    }
    int  repopulate_fail_sqlstate() const { return repopulate_fail_sqlstate_; }

    int  repopulate_count() const { return repopulate_count_; }

    // ---- IMirrorBackend overrides --------------------------------------
    oid_t create_mirror(oid_t source_oid,
                        const char* mirror_name,
                        const char* server_name) override {
        ++create_count_;
        if (create_fail_sqlstate_ != 0) {
            MirrorBackendError err{create_fail_sqlstate_, {}};
            std::strncpy(err.msg, create_fail_msg_, sizeof(err.msg) - 1);
            err.msg[sizeof(err.msg) - 1] = '\0';
            // One-shot: consume the injection so the next call succeeds
            // unless re-injected.
            create_fail_sqlstate_ = 0;
            create_fail_msg_[0] = '\0';
            throw err;
        }
        // Allocate a fresh mirror OID. Start at 1_000_000 to avoid
        // collision with real OIDs a test might also reference (real
        // openGauss OIDs are typically < 2^20). The fake counter is
        // monotonic per-instance, so two create_mirror() calls on the
        // same source produce distinct mirror OIDs.
        last_mirror_oid_ = ++next_mirror_oid_;
        mirrors_[last_mirror_oid_] = MirrorEntry{source_oid, mirror_name,
                                                 server_name};
        // F018: a freshly created mirror is non-empty — the create
        // path is the PROMOTE flow (not the post-restart REPOPULATE
        // flow). Seed a default row count of 1 so existing HOT-row
        // tests (Row 4/5/6) don't trigger the REPOPULATE branch.
        // Tests that need a specific count override via
        // set_mirror_row_count() before the next decide().
        if (mirror_row_counts_.find(last_mirror_oid_) == mirror_row_counts_.end()) {
            mirror_row_counts_[last_mirror_oid_] = 1;
        }
        return last_mirror_oid_;
    }

    void drop_mirror(oid_t mirror_oid) override {
        ++drop_count_;
        if (drop_fail_sqlstate_ != 0) {
            MirrorBackendError err{drop_fail_sqlstate_, {}};
            std::strncpy(err.msg, drop_fail_msg_, sizeof(err.msg) - 1);
            err.msg[sizeof(err.msg) - 1] = '\0';
            drop_fail_sqlstate_ = 0;
            drop_fail_msg_[0] = '\0';
            throw err;
        }
        // Idempotent: SPI's DROP FOREIGN TABLE IF EXISTS semantics — a
        // missing mirror is not an error.
        mirrors_.erase(mirror_oid);
    }

    oid_t resync_mirror(oid_t source_oid, oid_t old_mirror_oid) override {
        ++resync_count_;
        if (resync_fail_sqlstate_ != 0) {
            // The injection stays sticky (unlike create/drop one-shots)
            // because the state machine's COOLDOWN transition reads
            // failures_ counter in F007 — a one-shot would let the next
            // tick pretend success and lose the failure signal.
            return 0;
        }
        // Successful resync: drop old, allocate a new mirror with the
        // fresh schema (re-read from schemas_).
        mirrors_.erase(old_mirror_oid);
        last_mirror_oid_ = ++next_mirror_oid_;
        mirrors_[last_mirror_oid_] = MirrorEntry{source_oid, "", ""};
        return last_mirror_oid_;
    }

    std::vector<ColumnDef> get_source_columns(oid_t source_oid) override {
        auto it = schemas_.find(source_oid);
        if (it == schemas_.end()) return {};
        return it->second;
    }

    int64_t mirror_row_count(oid_t mirror_oid) override {
        auto it = mirror_row_counts_.find(mirror_oid);
        if (it == mirror_row_counts_.end()) return 0;
        return it->second;
    }

    int64_t source_row_count(oid_t source_oid) override {
        (void)source_oid;
        return source_size_;
    }

    int64_t repopulate_mirror(oid_t source_oid, oid_t mirror_oid) override {
        ++repopulate_count_;
        if (repopulate_fail_sqlstate_ != 0) {
            MirrorBackendError err{repopulate_fail_sqlstate_, {}};
            std::strncpy(err.msg, repopulate_fail_msg_, sizeof(err.msg) - 1);
            err.msg[sizeof(err.msg) - 1] = '\0';
            // One-shot, like create/drop injections.
            repopulate_fail_sqlstate_ = 0;
            repopulate_fail_msg_[0] = '\0';
            throw err;
        }
        // Successful repopulate: source has source_size_ rows; mirror
        // grows by the same amount. Tests seed source_size_ via
        // set_repopulate_source_size().
        mirror_row_counts_[mirror_oid] = mirror_row_counts_[mirror_oid] + source_size_;
        return source_size_;
    }
    void set_repopulate_source_size(int64_t n) { source_size_ = n; }
    int64_t repopulate_source_size() const { return source_size_; }

private:
    struct MirrorEntry {
        oid_t source_oid;
        std::string mirror_name;
        std::string server_name;
    };

    std::map<oid_t, std::vector<ColumnDef>> schemas_;
    std::map<oid_t, MirrorEntry>             mirrors_;
    oid_t next_mirror_oid_ = 1'000'000;
    oid_t last_mirror_oid_ = 0;

    int create_count_ = 0;
    int drop_count_   = 0;
    int resync_count_ = 0;

    int  create_fail_sqlstate_ = 0;
    char create_fail_msg_[256] = {0};
    int  drop_fail_sqlstate_   = 0;
    char drop_fail_msg_[256]   = {0};
    int  resync_fail_sqlstate_ = 0;

    std::map<oid_t, int64_t> mirror_row_counts_;
    int  repopulate_count_        = 0;
    int  repopulate_fail_sqlstate_ = 0;
    char repopulate_fail_msg_[256] = {0};
    int64_t source_size_ = 0;
};

}  // namespace timeflux::mot::test
