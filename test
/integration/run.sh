#!/usr/bin/env bash
# test/integration/run.sh — F016 integration runner.
#
# Stages:
#   1. ensure $PGDATA exists (refuse to gs_initdb)
#   2. ensure shared_preload_libraries='tfp_predictor, tfp_mot'
#      (touching postgresql.conf if either is missing)
#   3. build + install tfp_predictor.so (if not already)
#   4. build + install tfp_mot.so (includes the F007 MirrorManager +
#      SpiMirrorBackend + the test entry C functions)
#   5. start server (skip if already running) and wait for accepts
#   6. DROP/CREATE EXTENSION tfp_predictor; CREATE EXTENSION tfp_mot
#   7a. build + install tfp_mot_fdw.so (stub FDW for F016 harness)
#   7b. CREATE EXTENSION tfp_mot_fdw + CREATE SERVER mot_server
#   8. build and run test_mot_disabled + test_spi_backend +
#      test_mirror_create + test_mirror_drop
set -euo pipefail

# --- HARDCODED ENVIRONMENT (matches predictor's run.sh) ----------------
INSTALL=/home/omm/openGauss/openGauss-server/mppdb_temp_install
PGDATA=/home/omm/openGauss/data
LOGFILE=/home/omm/openGauss/log/openGauss.log
GS_CTL_START_CMD="gs_ctl start -D ${PGDATA} -Z single_node -l ${LOGFILE}"

PREDICTOR_DIR=/home/omm/openGauss/openGauss-server/contrib/TimeFluxPlus/predictor
MOT_DIR=/home/omm/openGauss/openGauss-server/contrib/TimeFluxPlus/mot

# IMPORTANT: mppdb_temp_install ships an older libstdc++ (max GLIBCXX_3.4.28)
# that cannot satisfy gaussdb (rebuilt against GLIBCXX_3.4.29). Prepend
# /usr/lib64 FIRST so the system's newer libstdc++ wins the dynamic-linker
# search; keep $INSTALL/lib AFTER so its openGauss-only libs (libpq, etc.)
# still resolve. Mirrors predictor's harness/init.sh.
export LD_LIBRARY_PATH="/usr/lib64:$INSTALL/lib:${LD_LIBRARY_PATH:-}"
export PATH="$INSTALL/bin:$PATH"
export PGPORT=5432
export PGUSER=omm
export PGDATABASE=postgres

echo "==> using PGDATA: $PGDATA"

# --- 1. refuse to gs_initdb ------------------------------------------
if [ ! -d "$PGDATA/base" ]; then
    echo "ERROR: $PGDATA does not exist. This script uses the user's" >&2
    echo "       pre-existing PGDATA; do not gs_initdb here." >&2
    exit 1
fi

# --- 2. ensure shared_preload_libraries='tfp_predictor, tfp_mot' -----
need_predictor=1
need_mot=1
if grep -qE "^shared_preload_libraries\s*=\s*'[^']*tfp_predictor" "$PGDATA/postgresql.conf"; then
    need_predictor=0
fi
if grep -qE "^shared_preload_libraries\s*=\s*'[^']*tfp_mot" "$PGDATA/postgresql.conf"; then
    need_mot=0
fi
if [ $need_predictor -eq 1 ] || [ $need_mot -eq 1 ]; then
    echo "==> rewriting shared_preload_libraries in $PGDATA/postgresql.conf"
    # First, comment-uncomment if present-but-empty.
    if grep -qE "^#shared_preload_libraries = ''" "$PGDATA/postgresql.conf"; then
        sed -i "s/^#shared_preload_libraries = ''/shared_preload_libraries = 'tfp_predictor, tfp_mot'/" \
            "$PGDATA/postgresql.conf"
    elif grep -qE "^shared_preload_libraries = '[^']*'" "$PGDATA/postgresql.conf"; then
        sed -i "s/^shared_preload_libraries = '[^']*'/shared_preload_libraries = 'tfp_predictor, tfp_mot'/" \
            "$PGDATA/postgresql.conf"
    else
        echo "shared_preload_libraries = 'tfp_predictor, tfp_mot'" >> "$PGDATA/postgresql.conf"
    fi
    echo "==> shared_preload_libraries change requires server restart"
    if gs_ctl status -D "$PGDATA" 2>/dev/null | grep -q 'server is running'; then
        gs_ctl stop -D "$PGDATA"
    fi
fi

# --- 3. build + install tfp_predictor (mot depends on its shmem) -----
echo "==> stage 3: ensure tfp_predictor.so is installed"
cd "$PREDICTOR_DIR"
if [ ! -f tfp_predictor.so ]; then
    make -j
fi
make install
cp -f tfp_predictor--1.0.sql "$INSTALL/share/postgresql/extension/tfp_predictor--1.0.sql"
cp -f tfp_predictor.control  "$INSTALL/share/postgresql/extension/tfp_predictor.control"

# --- 4. build + install tfp_mot --------------------------------------
echo "==> stage 4: build tfp_mot.so"
cd "$MOT_DIR"
make clean
make -j
test -f tfp_mot.so || { echo "ERROR: build did not produce tfp_mot.so" >&2; exit 1; }
make install
cp -f sql/tfp_mot--1.0.sql "$INSTALL/share/postgresql/extension/tfp_mot--1.0.sql"
cp -f tfp_mot.control      "$INSTALL/share/postgresql/extension/tfp_mot.control"

# --- 5. start server if not running ----------------------------------
echo "==> stage 5: ensure server is running"
if ! gs_ctl status -D "$PGDATA" 2>/dev/null | grep -q 'server is running'; then
    eval "$GS_CTL_START_CMD"
fi
for i in {1..30}; do
    if gsql -d postgres -c "SELECT 1;" >/dev/null 2>&1; then break; fi
    sleep 1
done

# --- 6. CREATE EXTENSION both --------------------------------------
echo "==> stage 6: CREATE EXTENSION tfp_predictor + tfp_mot"
gsql -d postgres -c "DROP EXTENSION IF EXISTS tfp_mot;"       >/dev/null 2>&1 || true
gsql -d postgres -c "DROP EXTENSION IF EXISTS tfp_predictor;" >/dev/null 2>&1 || true
gsql -d postgres -c "CREATE EXTENSION tfp_predictor;"
gsql -d postgres -c "CREATE EXTENSION tfp_mot;"

# --- 7a. build + install tfp_mot_fdw.so (stub FDW for F016 harness) ---
echo "==> stage 7a: build + install tfp_mot_fdw.so"
cd "$MOT_DIR/test/integration"
unset LD_LIBRARY_PATH
make clean
make tfp_mot_fdw.so
test -f tfp_mot_fdw.so || { echo "ERROR: tfp_mot_fdw.so did not build" >&2; exit 1; }
export LD_LIBRARY_PATH="$INSTALL/lib:${LD_LIBRARY_PATH:-}"
cp -f tfp_mot_fdw.so "$INSTALL/lib/postgresql/tfp_mot_fdw.so"
cp -f tfp_mot_fdw--1.0.sql "$INSTALL/share/postgresql/extension/tfp_mot_fdw--1.0.sql"
cp -f tfp_mot_fdw.control  "$INSTALL/share/postgresql/extension/tfp_mot_fdw.control"

# --- 7b. CREATE EXTENSION tfp_mot_fdw + CREATE SERVER mot_server -----
# Note: FDW name is `tfp_mot_fdw` (not `mot_fdw`) to avoid the
# openGauss kernel's pre-baked mot_fdw_* pg_proc rows. The server
# name is still `mot_server` because F007's kMotServerName constant
# hardcodes it.
echo "==> stage 7b: CREATE EXTENSION tfp_mot_fdw + SERVER"
gsql -d postgres -c "DROP EXTENSION IF EXISTS tfp_mot_fdw CASCADE;" >/dev/null 2>&1 || true
gsql -d postgres -c "CREATE EXTENSION tfp_mot_fdw;"
gsql -d postgres -c "DROP SERVER IF EXISTS mot_server CASCADE;"
gsql -d postgres -c "CREATE SERVER mot_server FOREIGN DATA WRAPPER tfp_mot_fdw;"

# NOTE: stage 4's build is the final tfp_mot.so the server runs with —
# it already includes the F006 SpiMirrorBackend AND the test entry
# symbol (tfp_mot_internal_spi_create_mirror) because both live in the
# same .so. We deliberately do NOT rebuild / reinstall at this point
# and we do NOT restart the server: a gs_ctl restart in this WSL2 env
# is unstable (the postmaster occasionally segfaults at the new process
# boundary, see W001 / F003_audit). The harness design is therefore
# "build once, install once, then run tests against the same .so for
# the lifetime of the postmaster" — the test relies on the server
# having started with the F006 .so from the very first start.

# --- 8. build and run integration tests -------------------------------
echo "==> stage 8: build and run integration tests"
cd "$MOT_DIR/test/integration"
unset LD_LIBRARY_PATH
make clean
make
export LD_LIBRARY_PATH="$INSTALL/lib:${LD_LIBRARY_PATH:-}"

./test_mot_disabled
./test_spi_backend
./test_mirror_create
./test_mirror_drop
./test_trigger_register
./test_write_fanout
./test_read_routing
./test_schema_drift
./test_fdw_noop
./test_resource_guard
echo "==> integration tests passed (F004/F007/F008/F009/F011/F012/F014/F016-stub-fix)"
