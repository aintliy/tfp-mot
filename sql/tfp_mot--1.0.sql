/* contrib/TimeFluxPlus/mot/sql/tfp_mot--1.0.sql */

-- complain if script is sourced in gsql, rather than via CREATE EXTENSION
\echo Use "CREATE EXTENSION tfp_mot" to load this file. \quit

-- Schema tfp_mot is implicitly created by the schema = 'tfp_mot' directive
-- in tfp_mot.control; do NOT CREATE SCHEMA here (openGauss forbids CREATE
-- inside an extension script except for objects the extension already owns).
GRANT USAGE ON SCHEMA tfp_mot TO PUBLIC;

-- F004 (v0.2): 8 SQL functions. M1+ will refine the bodies; the function
-- catalog (names + arg/return types) is locked in here.

-- 1. tfp_mot.status() — 1-row status snapshot. M0 returns 'OFF'.
CREATE FUNCTION tfp_mot.status(OUT mot_engine_state text)
RETURNS record
AS 'MODULE_PATHNAME', 'tfp_mot_status'
LANGUAGE C STRICT;

-- 2. tfp_mot.guc_show() — 21 rows, one per timeflux_mot.* GUC.
CREATE FUNCTION tfp_mot.guc_show()
RETURNS TABLE (name text,
               current_value text,
               source text,
               category text)
AS 'MODULE_PATHNAME', 'tfp_mot_guc_show'
LANGUAGE C STRICT;

-- 3. tfp_mot.mirror_list() — TableRegistry contents. M0 returns 0 rows.
CREATE FUNCTION tfp_mot.mirror_list()
RETURNS TABLE (source_oid          oid,
               mirror_oid          oid,
               mirror_name         text,
               state               text,
               last_promote_us     bigint,
               expire_us           bigint,
               cooldown_until_us   bigint)
AS 'MODULE_PATHNAME', 'tfp_mot_mirror_list'
LANGUAGE C STRICT;

-- 4. tfp_mot.action_log(since_us) — action-log entries with ts >= since_us.
--    M0 returns 0 rows. NOT STRICT because the arg has a default of 0.
CREATE FUNCTION tfp_mot.action_log(since_us bigint DEFAULT 0)
RETURNS TABLE (ts          bigint,
               table_oid   oid,
               action      text,
               pre_state   text,
               post_state  text,
               errcode     integer,
               note        text)
AS 'MODULE_PATHNAME', 'tfp_mot_action_log'
LANGUAGE C;

-- 5. tfp_mot.tick() — SQL-driven periodic decision-loop entry. M0 returns 0.
CREATE FUNCTION tfp_mot.tick()
RETURNS integer
AS 'MODULE_PATHNAME', 'tfp_mot_tick'
LANGUAGE C STRICT;

-- 6. tfp_mot.refresh_cache() — invalidate the per-backend TableRegistry.
--    M0 calls registry()->refresh() and returns true.
CREATE FUNCTION tfp_mot.refresh_cache()
RETURNS boolean
AS 'MODULE_PATHNAME', 'tfp_mot_refresh_cache'
LANGUAGE C STRICT;

-- 7. tfp_mot.register_table(source) — placeholder; M0 raises ERROR.
CREATE FUNCTION tfp_mot.register_table(source regclass)
RETURNS boolean
AS 'MODULE_PATHNAME', 'tfp_mot_register_table'
LANGUAGE C STRICT;

-- 8. tfp_mot.unregister_table(source) — placeholder; M0 raises ERROR.
CREATE FUNCTION tfp_mot.unregister_table(source regclass)
RETURNS boolean
AS 'MODULE_PATHNAME', 'tfp_mot_unregister_table'
LANGUAGE C STRICT;

-- F008 (M2 write-fanout): C entry + PL/pgSQL trigger wrapper.
-- The wrapper is what the trigger calls; it handles the nested-trigger
-- guard, the GUC-driven enabled switch, and the EXCEPTION envelope.
-- The C entry is forwarded to from inside the wrapper.

-- 9. tfp_mot_trigger_write_mirror — C entry.
--    Arg 0/1 (NEW/OLD bytea) are placeholders for F009's serialization;
--    F008 ignores them. The function is NOT STRICT because in F008's
--    wrapper we pass a 0-byte bytea ('\x'::bytea) rather than NULL —
--    NULL would cause STRICT to short-circuit before our body runs.
CREATE FUNCTION tfp_mot_trigger_write_mirror(
    tg_new     bytea,
    tg_old     bytea,
    tg_op      text,
    source_oid oid
) RETURNS oid
AS 'MODULE_PATHNAME', 'tfp_mot_trigger_write_mirror'
LANGUAGE C;

-- 10. tfp_mot.mirror_write — PL/pgSQL trigger wrapper.
--     pg_trigger_depth() > 1 means we're nested (depth 1 is top-level).
--     The M2 spec has a typo saying `> 0`; the implementation uses `> 1`
--     to match openGauss/PostgreSQL semantics. F009 will rely on the
--     same check when the body actually performs SPI.
--
--     Note on RETURN: openGauss PL/pgSQL rejects `RETURN
--     COALESCE(NEW, OLD)` in a trigger function (the parser only
--     accepts a record/row variable, not a COALESCE expression). The
--     standard `IF TG_OP = 'DELETE' THEN RETURN OLD; ELSE RETURN NEW;`
--     pattern is used instead; this is the canonical openGauss/PG
--     pattern for row-returning triggers.
--
--     Note on current_setting: openGauss 7.x ships only the 1-arg
--     `current_setting(text)` form (the 2-arg `current_setting(text,
--     boolean)` form added in PG 9.6 is NOT available in PL/pgSQL on
--     this kernel). We read the GUC inside a nested BEGIN/EXCEPTION
--     block and default to 'on' (enabled) on any error — same
--     missing_ok=true semantics as the PG 9.6+ built-in.
CREATE OR REPLACE FUNCTION tfp_mot.mirror_write()
RETURNS trigger
LANGUAGE plpgsql AS $tfp_mot_mw$
DECLARE
    v_oid       oid;
    v_new_bytea bytea;
    v_old_bytea bytea;
    v_fanout    text;
BEGIN
    -- 0. Nested-trigger guard (defensive — mot_fdw mirrors do not have
    --    BEFORE triggers, but a future implementation might).
    IF pg_trigger_depth() > 1 THEN
        IF TG_OP = 'DELETE' THEN RETURN OLD; ELSE RETURN NEW; END IF;
    END IF;

    -- 1. Global write-fanout switch. Read with missing_ok semantics
    --    via a nested exception block (openGauss lacks the 2-arg
    --    current_setting(text, bool) overload).
    BEGIN
        v_fanout := current_setting('timeflux_mot.write_fanout.enabled');
    EXCEPTION WHEN OTHERS THEN
        v_fanout := 'on';  -- default: write-fanout enabled
    END;
    IF v_fanout = 'off' THEN
        IF TG_OP = 'DELETE' THEN RETURN OLD; ELSE RETURN NEW; END IF;
    END IF;

    -- 2. Serialize NEW/OLD into bytea and forward to C. The C
    --    entry passes the raw bytes to the SPI TU's
    --    trigger_write_mirror body, which parses the text back
    --    into Datums for the INSERT/UPDATE/DELETE parameter list.
    --    IF/ELSE pattern instead of COALESCE: COALESCE(NEW, OLD)
    --    is rejected by the openGauss PL/pgSQL parser (see
    --    opengauss_7x_plpgsql_guc_quirks.md).
    IF TG_OP = 'DELETE' THEN
        v_new_bytea := NULL;
        v_old_bytea := convert_to(OLD::text, 'UTF8');
    ELSIF TG_OP = 'INSERT' THEN
        v_new_bytea := convert_to(NEW::text, 'UTF8');
        v_old_bytea := NULL;
    ELSE
        v_new_bytea := convert_to(NEW::text, 'UTF8');
        v_old_bytea := convert_to(OLD::text, 'UTF8');
    END IF;

    v_oid := tfp_mot_trigger_write_mirror(v_new_bytea, v_old_bytea, TG_OP, TG_RELID);

    IF TG_OP = 'DELETE' THEN RETURN OLD; ELSE RETURN NEW; END IF;

EXCEPTION WHEN OTHERS THEN
    -- Failure must NOT abort the main transaction. The C entry already
    -- handles the COOLDOWN bookkeeping + rate-limited WARNING; this
    -- envelope catches anything that escapes (e.g. a syntax error in
    -- a future helper SQL function or a missing C entry symbol).
    RAISE WARNING 'tfp_mot: mirror_write trigger failed on %.% (%): %',
        TG_TABLE_SCHEMA, TG_TABLE_NAME, TG_OP, SQLERRM;
    IF TG_OP = 'DELETE' THEN RETURN OLD; ELSE RETURN NEW; END IF;
END;
$tfp_mot_mw$;

-- 11. tfp_mot.install_mirror_write_trigger(src)
--     Idempotent BEFORE INSERT/UPDATE/DELETE trigger installation.
--     Returns true if a new trigger was created; false if one already
--     existed (idempotent re-call). Called from C-side
--     tfp_mot.register_table via SPI; can also be invoked manually by
--     a DBA for debugging.
--
--     Trigger name format: kTriggerNamePrefix || oid =
--     'tfp_mot_mirror_write_' || src::oid. NAMEDATALEN=64 leaves
--     plenty of room for any practical OID width.
CREATE OR REPLACE FUNCTION tfp_mot.install_mirror_write_trigger(src regclass)
RETURNS boolean
LANGUAGE plpgsql AS $tfp_mot_imt$
DECLARE
    v_oid    oid := src::oid;
    v_name   text;
    v_schema text;
    v_table  text;
    v_count  int;
BEGIN
    v_name := 'tfp_mot_mirror_write_' || v_oid::text;
    SELECT n.nspname, c.relname INTO v_schema, v_table
      FROM pg_class c JOIN pg_namespace n ON c.relnamespace = n.oid
     WHERE c.oid = v_oid;
    IF v_schema IS NULL THEN
        RAISE EXCEPTION
            'tfp_mot.install_mirror_write_trigger: OID % not in pg_class', v_oid;
    END IF;
    SELECT count(*) INTO v_count FROM pg_trigger
     WHERE tgrelid = v_oid AND tgname = v_name AND NOT tgisinternal;
    IF v_count > 0 THEN
        RETURN false;  -- already installed; idempotent no-op
    END IF;
    EXECUTE format(
        'CREATE TRIGGER %I BEFORE INSERT OR UPDATE OR DELETE ON %I.%I '
        'FOR EACH ROW EXECUTE PROCEDURE tfp_mot.mirror_write()',
        v_name, v_schema, v_table);
    RETURN true;
END;
$tfp_mot_imt$;

-- 12. tfp_mot.uninstall_mirror_write_trigger(src)
--     Drops the per-source trigger if present. Returns true if a
--     trigger was dropped; false if there was none (idempotent).
--     Called from C-side tfp_mot.unregister_table via SPI; safe to
--     call repeatedly.
CREATE OR REPLACE FUNCTION tfp_mot.uninstall_mirror_write_trigger(src regclass)
RETURNS boolean
LANGUAGE plpgsql AS $tfp_mot_umt$
DECLARE
    v_oid    oid := src::oid;
    v_name   text;
    v_schema text;
    v_table  text;
    v_count  int;
BEGIN
    v_name := 'tfp_mot_mirror_write_' || v_oid::text;
    SELECT n.nspname, c.relname INTO v_schema, v_table
      FROM pg_class c JOIN pg_namespace n ON c.relnamespace = n.oid
     WHERE c.oid = v_oid;
    IF v_schema IS NULL THEN
        -- Source already dropped; idempotent.
        RETURN false;
    END IF;
    SELECT count(*) INTO v_count FROM pg_trigger
     WHERE tgrelid = v_oid AND tgname = v_name AND NOT tgisinternal;
    IF v_count = 0 THEN
        RETURN false;  -- nothing to drop
    END IF;
    EXECUTE format(
        'DROP TRIGGER IF EXISTS %I ON %I.%I',
        v_name, v_schema, v_table);
    RETURN true;
END;
$tfp_mot_umt$;

-- F012 (M4 schema-sync): C entry + PL/pgSQL event trigger wrapper.
--
--   The C entry is the dispatcher: it converts any exception thrown
--   by SchemaSyncer::on_post_alter into a WARNING so the outer
--   ALTER TABLE always commits.
--
--   The PL/pgSQL wrapper:
--     1. Early-returns on timeflux_mot.schema_sync.enabled = 'off'
--        (DBA-controlled global switch).
--     2. Walks pg_event_trigger_ddl_commands() filtering
--        object_type = 'table' (excludes 'table column' and other
--        sub-objects; per M4 spec §设计决定 line 9).
--     3. For each row, calls tfp_mot_sync_after_alter(rec.objid).
--
--   The event trigger fires on ddl_command_end for ALTER TABLE and
--   ALTER FOREIGN TABLE. The 'view' / 'sequence' tags are NOT
--   included (M4 spec §Boundary line 28 — CREATE OR REPLACE VIEW
--   is a no-op for mirrors).
--
--   Per the openGauss 7.x PL/pgSQL quirks memory: 2-arg
--   current_setting(text, bool) is unavailable. The GUC check
--   uses the nested BEGIN/EXCEPTION pattern with default 'on'.

-- 13. tfp_mot_sync_after_alter — C entry.
--     Strict: PG_GETARG_OID(0) is the only arg; if the PL/pgSQL
--     wrapper passes NULL (it never does), STRICT short-circuits.
--     Language C, called from PL/pgSQL event trigger wrapper.
CREATE FUNCTION tfp_mot_sync_after_alter(source_oid oid)
RETURNS void
AS 'MODULE_PATHNAME', 'tfp_mot_sync_after_alter'
LANGUAGE C STRICT;

-- 14. tfp_mot_alter_end_trigger_func — PL/pgSQL event trigger wrapper.
--     The wrapper handles the GUC early-return (per spec §设计决定
--     line 17) and the DDL-command list iteration (per spec §设计决定
--     line 9-10). The C entry is a pure dispatcher.
CREATE OR REPLACE FUNCTION tfp_mot_alter_end_trigger_func()
RETURNS event_trigger
LANGUAGE plpgsql AS $tfp_mot_aetf$
DECLARE
    rec        record;
    v_enabled  text;
BEGIN
    -- 1. Global schema-sync switch. Read with missing_ok
    --    semantics via a nested exception block (openGauss
    --    lacks the 2-arg current_setting(text, bool) overload).
    BEGIN
        v_enabled := current_setting('timeflux_mot.schema_sync.enabled');
    EXCEPTION WHEN OTHERS THEN
        v_enabled := 'on';  -- default: schema-sync enabled
    END;
    IF v_enabled = 'off' THEN
        RETURN;
    END IF;

    -- 2. Walk the DDL command list, filtering to object_type='table'.
    --    pg_event_trigger_ddl_commands() returns rows for the
    --    sub-objects too (e.g. 'table column' for ALTER TABLE
    --    ADD COLUMN); the outer 'table' row carries the OID we want.
    --    The M4 spec calls this out explicitly: "classid = 'pg_class'
    --    filter to get the OID of the ALTER'd source table".
    FOR rec IN
        SELECT * FROM pg_event_trigger_ddl_commands()
        WHERE object_type = 'table'
    LOOP
        -- 3. Dispatch to the C entry. The wrapper catches no
        --    exception here — the C entry already converts
        --    any failure to ereport(WARNING, ...), so the
        --    outer ALTER commits.
        PERFORM tfp_mot_sync_after_alter(rec.objid);
    END LOOP;
END;
$tfp_mot_aetf$;

-- 15. tfp_mot_alter_end — event trigger.
--     Fires on ddl_command_end for ALTER TABLE and ALTER FOREIGN
--     TABLE. The WHEN TAG IN (...) filter is evaluated by the
--     event trigger machinery itself; the PL/pgSQL wrapper
--     (and C entry) are only invoked for matching tags.
--
--     DROP TABLE is intentionally NOT in the WHEN TAG list —
--     DROP is handled by the object_access_hook (OAT_DROP)
--     in F013, which fires earlier (before commit) and has
--     access to (classid, objid, subid). Mixing the two paths
--     for DROP would cause race conditions on which path
--     cleans up first.
CREATE EVENT TRIGGER tfp_mot_alter_end
    ON ddl_command_end
    WHEN TAG IN ('ALTER TABLE', 'ALTER FOREIGN TABLE')
    EXECUTE PROCEDURE tfp_mot_alter_end_trigger_func();
