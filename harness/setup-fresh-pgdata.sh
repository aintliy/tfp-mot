#!/usr/bin/env bash
# harness/setup-fresh-pgdata.sh — bootstrap a clean PGDATA for tfp_mot
# testing against a real `ENABLE_MOT=1` openGauss build.
#
# This script does what F023's "Task 4: Initialize a fresh data
# directory for real MOT" did inline. It is idempotent: if PGDATA
# already exists with a `base/` subdir, the script stops with a
# warning (use `TFP_FORCE_INIT=1` to nuke + reinit).
#
# What it does (in order):
#   1. Verifies the openGauss binary is real-MOT-built (links
#      `mot_fdw_handler` and the MOT engine C++ symbols).
#   2. Patches postgresql.conf: shared_preload_libraries, port,
#      listen_addresses, enable_mot_server=on, enable_incremental
#      _checkpoint=off (the last is mandatory — MOT refuses
#      CREATE FOREIGN TABLE when incremental checkpoint is on).
#   3. Patches pg_hba.conf to local trust auth (so libpq tests can
#      connect via Unix socket without password).
#   4. gs_initdb if PGDATA is missing, or skips if present.
#   5. Starts the server and waits for `SELECT 1;` to succeed.
#
# Usage:
#   export PGDATA=/home/omm/openGauss/data_mot
#   bash harness/setup-fresh-pgdata.sh
#   bash harness/init.sh

set -euo pipefail

# ---- Resolve paths so the script can be invoked from anywhere --------
HARNESS_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(cd "$HARNESS_DIR/.." && pwd)"

# ---- env-var validation ---------------------------------------------
: "${PGDATA:?ERROR: PGDATA not set. Export PGDATA=/path/to/opengauss/data before running.}"
INSTALL="${INSTALL:-/home/omm/openGauss/openGauss-server/mppdb_temp_install}"
if [ ! -x "$INSTALL/bin/gs_ctl" ]; then
    echo "ERROR: openGauss gs_ctl not found at $INSTALL/bin/gs_ctl" >&2
    echo "  Hint: rebuild openGauss with --enable-mot and make install" >&2
    exit 1
fi

export PGDATA INSTALL
export LD_LIBRARY_PATH="/usr/lib64:$INSTALL/lib:${LD_LIBRARY_PATH:-}"
export PATH="$INSTALL/bin:$PATH"
export PGPORT="${PGPORT:-5432}"
export PGUSER="${PGUSER:-omm}"

echo "==> setup-fresh-pgdata.sh starting"
echo "    PGDATA  = $PGDATA"
echo "    INSTALL = $INSTALL"

# ---- 0. Verify the openGauss binary is real-MOT-built ---------------
echo "==> verifying openGauss binary has real MOT symbols"
if ! nm -D "$INSTALL/bin/gaussdb" 2>/dev/null > /tmp/gaussdb.nm && grep -qE 'mot_fdw_handler|MOTCheckIsEnable' /tmp/gaussdb.nm; then
    echo "ERROR: $INSTALL/bin/gaussdb is missing MOT engine symbols." >&2
    echo "  Hint: reconfigure with --enable-mot and rebuild:" >&2
    echo "    cd openGauss-server && ./configure --enable-mot [other opts]" >&2
    echo "    make -j && make install" >&2
    rm -f /tmp/gaussdb.nm
    exit 1
fi
rm -f /tmp/gaussdb.nm
echo "    OK: real MOT engine detected"

# ---- 1. gs_initdb if PGDATA is missing (or TFP_FORCE_INIT=1) ----------
if [ -d "$PGDATA/base" ] && [ "${TFP_FORCE_INIT:-0}" != "1" ]; then
    echo "==> PGDATA already initialized at $PGDATA (TFP_FORCE_INIT=1 to nuke + reinit)"
else
    if [ -d "$PGDATA/base" ] && [ "${TFP_FORCE_INIT:-0}" = "1" ]; then
        echo "==> TFP_FORCE_INIT=1: nuking $PGDATA"
        rm -rf "$PGDATA"
    fi
    echo "==> running gs_initdb"
    PWFILE="$(mktemp -t tfp_pwfile.XXXXXX)"
    printf 'Aa1_ComplexPassw0rd_XyZ\nAa1_ComplexPassw0rd_XyZ\n' > "$PWFILE"
    "$INSTALL/bin/gs_initdb" -D "$PGDATA" --nodename=single_node -U "$PGUSER" --pwfile="$PWFILE"
    rm -f "$PWFILE"
fi

# ---- 2. Patch postgresql.conf ---------------------------------------
echo "==> patching postgresql.conf"
PGCONF="$PGDATA/postgresql.conf"
# Idempotent: only add the block if shared_preload_libraries doesn't
# already include tfp_mot.
if ! grep -qE "^shared_preload_libraries\s*=\s*'[^']*tfp_mot" "$PGCONF"; then
    cat >> "$PGCONF" <<'EOF'

# tfp_mot harness additions (F023 + F018)
shared_preload_libraries = 'tfp_predictor, tfp_mot'
port = 5432
listen_addresses = 'localhost'
enable_mot_server = on
enable_incremental_checkpoint = off  # MOT refuses CREATE FOREIGN TABLE under incremental
EOF
else
    echo "    shared_preload_libraries already configured; skipping"
fi

# ---- 3. Patch pg_hba.conf (trust local auth) ------------------------
echo "==> patching pg_hba.conf"
PGHBA="$PGDATA/pg_hba.conf"
if ! grep -qE "^local\s+all\s+all\s+all\s+trust" "$PGHBA"; then
    cat > "$PGHBA" <<'EOF'
local   all             all                                     trust
host    all             all             127.0.0.1/32            trust
host    all             all             ::1/128                 trust
EOF
else
    echo "    pg_hba.conf already trust-mode; skipping"
fi

# ---- 4. Start the server and wait for accepts ----------------------
echo "==> starting server"
if "$INSTALL/bin/gs_ctl" status -D "$PGDATA" 2>/dev/null | grep -q 'server is running'; then
    echo "    server already running, skipping start"
else
    "$INSTALL/bin/gs_ctl" start -D "$PGDATA" -Z single_node -l /tmp/gs_tfp_setup.log 2>&1 | tail -3
fi

# ---- 5. Wait for the server to accept connections ------------------
echo "==> waiting for server accepts"
for i in {1..30}; do
    if gsql -d postgres -p "$PGPORT" -c "SELECT 1;" >/dev/null 2>&1; then
        echo "    server is ready (PID via gs_ctl status:)"
        "$INSTALL/bin/gs_ctl" status -D "$PGDATA" 2>&1 | grep "PID" || true
        break
    fi
    sleep 1
    if [ "$i" -eq 30 ]; then
        echo "ERROR: server did not become ready in 30s" >&2
        echo "  Check /tmp/gs_tfp_setup.log" >&2
        exit 1
    fi
done

echo
echo "==> setup-fresh-pgdata.sh complete"
echo "    PGDATA ready at $PGDATA (MOT FDW + harness GUCs configured)"
echo "    Next: bash harness/init.sh"
