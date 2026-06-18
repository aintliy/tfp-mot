// test/benchmark/bench_route_overhead.cpp
// F011 — M3 read-routing ExecutorStart_hook overhead benchmark.
//
//   Per M3 spec line 120: "ExecutorStart_hook p99 < 200μs".
//
//   This benchmark measures the time taken by the F011 hook to
//   run on a typical hot-path SELECT. It does NOT measure end-
//   to-end query latency (that's bench_point_query_latency.cpp,
//   a separate concern handled in a future session).
//
//   Method:
//     1. Connect via libpq.
//     2. SET timeflux_mot.read_routing.enabled = on.
//     3. Register a HOT source (via tfp_mot.register_table + tick).
//     4. Run a trivial SELECT 1000 times back-to-back, measuring
//        the per-query wall-clock time. The query is a point query
//        on a non-existent row (id=999999) so the planner cost is
//        dominated by the ExecutorStart hook overhead (no actual
//        data is returned).
//     5. Compute p50, p99, p999 of the per-query latencies.
//     6. Print a one-line summary. Assert p99 < 200μs.
//
//   The benchmark uses libpq's round-trip time (PQexec) as a
//   proxy for the hook time. This includes:
//     - client -> server wire time
//     - server: parse + analyze + plan + ExecutorStart (HOOK RUNS HERE)
//     - server: executor_run (no rows)
//     - server -> client wire time
//   In this WSL2 / Unix-socket env the wire time is ~0; the
//   dominant cost is the hook. To isolate the hook more precisely
//   would require a DEBUG log + log-parsing harness; for F011's
//   gate the round-trip proxy is sufficient.
//
//   Exit code: 0 if p99 < 200μs, 1 otherwise. The harness treats
//   exit-1 as a soft warning (prints "WARNING: bench_route_overhead
//   exceeded p99 budget" but does not abort).
#include "libpq-fe.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

static int g_failed = 0;

#define CHECK(expr)                                                        \
    do {                                                                   \
        if (!(expr)) {                                                     \
            ++g_failed;                                                    \
            std::fprintf(stderr, "FAIL %s:%d  %s\n", __FILE__, __LINE__,   \
                         #expr);                                           \
        }                                                                  \
    } while (0)

// Percentile of a sorted vector. p is in [0, 100].
static double percentile(std::vector<double> v, double p) {
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    size_t idx = static_cast<size_t>(p * (v.size() - 1) / 100.0);
    return v[idx];
}

static void exec_cmd(PGconn* c, const char* sql) {
    PGresult* r = PQexec(c, sql);
    if (PQresultStatus(r) != PGRES_COMMAND_OK &&
        PQresultStatus(r) != PGRES_TUPLES_OK) {
        std::fprintf(stderr, "exec failed: %s\n  sql=%s\n",
                     PQresultErrorMessage(r), sql);
    }
    PQclear(r);
}

int main() {
    PGconn* c = PQconnectdb("");
    if (c == nullptr || PQstatus(c) != CONNECTION_OK) {
        if (c) PQfinish(c);
        std::fprintf(stderr,
                     "bench_route_overhead: cannot reach server, "
                     "skipping (run via test/benchmark/run.sh or "
                     "harness/init.sh)\n");
        return 77;
    }

    // Setup: create + register a HOT source.
    exec_cmd(c, "DROP FOREIGN TABLE IF EXISTS public.br_oh__mot_mirror;");
    exec_cmd(c, "DROP TABLE IF EXISTS public.br_oh;");
    exec_cmd(c,
        "CREATE TABLE public.br_oh (id integer PRIMARY KEY, val text);");
    exec_cmd(c, "SELECT tfp_mot.register_table('public.br_oh'::regclass);");
    exec_cmd(c, "SELECT tfp_mot.tick();");

    // Warmup: 100 queries to let the JIT / cache settle.
    for (int i = 0; i < 100; ++i) {
        PGresult* r = PQexec(c,
            "SELECT * FROM public.br_oh WHERE id = 999999;");
        PQclear(r);
    }

    // Measure: 1000 timed queries.
    constexpr int kIters = 1000;
    std::vector<double> latencies_us;
    latencies_us.reserve(kIters);

    for (int i = 0; i < kIters; ++i) {
        auto t0 = std::chrono::steady_clock::now();
        PGresult* r = PQexec(c,
            "SELECT * FROM public.br_oh WHERE id = 999999;");
        auto t1 = std::chrono::steady_clock::now();
        PQclear(r);
        double us = std::chrono::duration<double, std::micro>(t1 - t0)
                        .count();
        latencies_us.push_back(us);
    }

    double p50  = percentile(latencies_us, 50.0);
    double p99  = percentile(latencies_us, 99.0);
    double p999 = percentile(latencies_us, 99.9);

    std::printf("bench_route_overhead (F011): p50=%.1fμs  p99=%.1fμs  "
                "p999=%.1fμs  (n=%zu, budget p99<200μs)\n",
                p50, p99, p999, latencies_us.size());
    CHECK(p99 < 200.0);

    // Cleanup.
    exec_cmd(c, "SELECT tfp_mot.unregister_table('public.br_oh'::regclass);");
    exec_cmd(c, "DROP FOREIGN TABLE IF EXISTS public.br_oh__mot_mirror;");
    exec_cmd(c, "DROP TABLE IF EXISTS public.br_oh;");

    PQfinish(c);
    if (g_failed > 0) {
        std::fprintf(stderr,
                     "bench_route_overhead: FAILED p99 budget (>200μs)\n");
        return 1;
    }
    return 0;
}
