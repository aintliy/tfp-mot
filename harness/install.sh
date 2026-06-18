#!/usr/bin/env bash
# harness/install.sh — install/build/start/load driver for tfp_mot.
#
# This script does everything needed to make tfp_mot available on a
# running openGauss instance, WITHOUT running tests or stopping the
# server:
#   - validate env vars
#   - build tfp_mot.so (and the stub FDW if TFP_USE_STUB_FDW=1)
#   - install the .so/SQL/control files into mppdb_temp_install
#   - ensure the server is running with the right preload settings
#   - DROP + CREATE the extension chain
#
# It is idempotent: repeated runs rebuild/reinstall and recreate the
# extensions, leaving the server ready for use.
#
# Usage:
#   export PGDATA=/home/omm/openGauss/data_mot
#   export TFP_SRC=/home/omm/openGauss/openGauss-server/contrib/TimeFluxPlus/mot
#   export TFP_BUILD="$TFP_SRC"
#   bash harness/install.sh
#
# After this script succeeds, tfp_mot is loaded and ready. You can then
# run tests via harness/init.sh or use the SQL/C++ APIs directly.

set -euo pipefail

# ---- Resolve paths so the script can be invoked from anywhere --------
HARNESS_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(cd "$HARNESS_DIR/.." && pwd)"
PREDICTOR_DIR="$(cd "$PROJECT_DIR/../predictor" 2>/dev/null && pwd || echo "")"

# ---- 0a. env-var validation -----------------------------------------
: "${PGDATA:?ERROR: PGDATA not set. Export PGDATA=/path/to/opengauss/data before running.}"
: "${TFP_SRC:?ERROR: TFP_SRC not set. Export TFP_SRC=/path/to/tfp_mot/source.}"
: "${TFP_BUILD:?ERROR: TFP_BUILD not set. Export TFP_BUILD=/path/to/tfp_mot/build (may equal TFP_SRC).}"
export PGDATA TFP_SRC TFP_BUILD

# Default to the user's pre-existing openGauss deployment.
INSTALL="${INSTALL:-/home/omm/openGauss/openGauss-server/mppdb_temp_install}"
if [ -x "$INSTALL/bin/gs_ctl" ]; then
    export LD_LIBRARY_PATH="/usr/lib64:$INSTALL/lib:${LD_LIBRARY_PATH:-}"
    export PATH="$INSTALL/bin:$PATH"
fi
export PGPORT="${PGPORT:-5432}"
export PGUSER="${PGUSER:-omm}"

echo "==> harness/install.sh starting"
echo "    PGDATA    = $PGDATA"
echo "    TFP_SRC   = $TFP_SRC"
echo "    TFP_BUILD = $TFP_BUILD"
echo "    INSTALL   = $INSTALL"

# ---- 0b. JSON self-check --------------------------------------------
export TFP_HARNESS_DIR="$HARNESS_DIR"
export TFP_PROJECT_DIR="$PROJECT_DIR"
python3 - <<'PYEOF'
import json, os, sys
harness_dir = os.environ["TFP_HARNESS_DIR"]
project_dir = os.environ["TFP_PROJECT_DIR"]
json_path = os.path.join(harness_dir, "mot-harness.json")
with open(json_path) as f:
    j = json.load(f)

ids = [f["id"] for f in j["features"]]
dups = {x for x in ids if ids.count(x) > 1}
if dups:
    sys.exit(f"FAIL: duplicate feature ids: {sorted(dups)}")

id_set = set(ids)
for f in j["features"]:
    for dep in f.get("depends_on", []):
        if dep not in id_set:
            sys.exit(f"FAIL: feature {f['id']} depends on missing id {dep}")

for m in j["modules"]:
    spec_path = os.path.join(project_dir, "docs", "specs", os.path.basename(m["spec"]))
    if not os.path.exists(spec_path):
        sys.exit(f"FAIL: module {m['id']} spec not found at {spec_path}")

print(f"OK: harness/mot-harness.json schema valid ({len(ids)} features, {len(j['modules'])} modules)")
PYEOF

echo "==> stage 0 OK (env + JSON self-check passed)"

# ---- Stage 1: build tfp_mot.so --------------------------------------
echo "==> stage 1: build tfp_mot.so in $TFP_BUILD"
cd "$TFP_BUILD"
make clean
make -j
test -f "$TFP_BUILD/tfp_mot.so" || { echo "ERROR: build did not produce $TFP_BUILD/tfp_mot.so" >&2; exit 1; }
echo "==> stage 1 OK (built $TFP_BUILD/tfp_mot.so)"

# Install the .so and the SQL bundle into mppdb_temp_install.
echo "==> stage 1b: install into $INSTALL"
cd "$TFP_BUILD"
make install
cp -f "$TFP_SRC/sql/tfp_mot--1.0.sql" "$INSTALL/share/postgresql/extension/tfp_mot--1.0.sql"
cp -f "$TFP_SRC/tfp_mot.control"      "$INSTALL/share/postgresql/extension/tfp_mot.control"
echo "==> stage 1b OK (installed into $INSTALL/share/postgresql/extension/)"

# Optional stub FDW for test environments without real MOT.
if [ "${TFP_USE_STUB_FDW:-0}" = "1" ]; then
  echo "==> stage 1c: build + install tfp_mot_fdw.so (stub)"
  cd "$TFP_SRC/test/integration"
  unset LD_LIBRARY_PATH
  make clean
  make tfp_mot_fdw.so
  test -f tfp_mot_fdw.so || { echo "ERROR: tfp_mot_fdw.so did not build" >&2; exit 1; }
  export LD_LIBRARY_PATH="/usr/lib64:$INSTALL/lib:${LD_LIBRARY_PATH:-}"
  cp -f tfp_mot_fdw.so "$INSTALL/lib/postgresql/tfp_mot_fdw.so"
  cp -f tfp_mot_fdw--1.0.sql "$INSTALL/share/postgresql/extension/tfp_mot_fdw--1.0.sql"
  cp -f tfp_mot_fdw.control  "$INSTALL/share/postgresql/extension/tfp_mot_fdw.control"
  echo "==> stage 1c OK (tfp_mot_fdw stub installed)"
else
  echo "==> stage 1c: skipped (TFP_USE_STUB_FDW!=1; real mot_fdw assumed)"
fi

# ---- Stage 2: start the server --------------------------------------
echo "==> stage 2: ensure openGauss is running on $PGDATA"
if [ ! -d "$PGDATA/base" ]; then
    echo "ERROR: $PGDATA/base does not exist. Run harness/setup-fresh-pgdata.sh first." >&2
    exit 1
fi
if ! grep -qE "^shared_preload_libraries\s*=\s*'[^']*tfp_mot" "$PGDATA/postgresql.conf"; then
    echo "==> adding tfp_mot to shared_preload_libraries in postgresql.conf"
    sed -i "s/^#shared_preload_libraries = ''/shared_preload_libraries = 'tfp_predictor, tfp_mot'/" "$PGDATA/postgresql.conf"
    if ! grep -qE "^shared_preload_libraries\s*=\s*'[^']*tfp_mot" "$PGDATA/postgresql.conf"; then
        sed -i "s/^shared_preload_libraries = '[^']*'/shared_preload_libraries = 'tfp_predictor, tfp_mot'/" "$PGDATA/postgresql.conf"
    fi
fi
if ! gs_ctl status -D "$PGDATA" 2>/dev/null | grep -q 'server is running'; then
    echo "==> starting server"
    gs_ctl start -D "$PGDATA" -Z single_node -l "$INSTALL/../log/openGauss.log" 2>/dev/null \
        || gs_ctl start -D "$PGDATA" -Z single_node
else
    echo "==> server already running, skipping start"
fi
for i in {1..30}; do
    if gsql -d postgres -c "SELECT 1;" >/dev/null 2>&1; then break; fi
    sleep 1
done
gsql -d postgres -c "SELECT 1;" >/dev/null 2>&1 || { echo "ERROR: server did not become ready" >&2; exit 1; }
echo "==> stage 2 OK (server ready)"

# ---- Stage 3: load extensions ---------------------------------------
echo "==> stage 3: DROP + CREATE EXTENSION (mot_fdw|tfp_mot_fdw) + mot_server + tfp_mot + tfp_predictor"
gsql -d postgres -c "DROP EXTENSION IF EXISTS tfp_mot CASCADE;"          >/dev/null 2>&1 || true
gsql -d postgres -c "DROP EXTENSION IF EXISTS tfp_predictor CASCADE;"     >/dev/null 2>&1 || true
if [ "${TFP_USE_STUB_FDW:-0}" = "1" ]; then
  gsql -d postgres -c "DROP EXTENSION IF EXISTS tfp_mot_fdw CASCADE;"     >/dev/null 2>&1 || true
else
  gsql -d postgres -c "DROP EXTENSION IF EXISTS mot_fdw CASCADE;"         >/dev/null 2>&1 || true
fi
gsql -d postgres -c "DROP SERVER IF EXISTS mot_server CASCADE;"          >/dev/null 2>&1 || true
if [ "${TFP_USE_STUB_FDW:-0}" = "1" ]; then
  gsql -d postgres -c "CREATE EXTENSION tfp_mot_fdw;"
  gsql -d postgres -c "CREATE SERVER mot_server FOREIGN DATA WRAPPER tfp_mot_fdw;"
else
  gsql -d postgres -c "CREATE EXTENSION IF NOT EXISTS mot_fdw;"
  gsql -d postgres -c "CREATE SERVER mot_server FOREIGN DATA WRAPPER mot_fdw;"
fi
gsql -d postgres -c "GRANT USAGE ON FOREIGN SERVER mot_server TO PUBLIC;"
gsql -d postgres -c "CREATE EXTENSION tfp_predictor;"
gsql -d postgres -c "CREATE EXTENSION tfp_mot;"
FUNCTION_COUNT=$(gsql -d postgres -At -c "SELECT count(*) FROM pg_proc p JOIN pg_namespace n ON p.pronamespace = n.oid WHERE n.nspname = 'tfp_mot';")
if [ "$FUNCTION_COUNT" -lt 8 ]; then
    echo "ERROR: expected >= 8 tfp_mot.* functions, got $FUNCTION_COUNT" >&2
    exit 1
fi
echo "==> stage 3 OK (extensions installed, $FUNCTION_COUNT tfp_mot.* functions visible, TFP_USE_STUB_FDW=${TFP_USE_STUB_FDW:-0})"

echo "==> harness/install.sh complete"
echo "    tfp_mot is loaded and the server is still running."
echo "    Run 'bash harness/init.sh' to execute tests, or use the APIs directly."
