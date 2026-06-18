/* test/integration/tfp_mot_fdw--1.0.sql */

-- complain if script is sourced in gsql, rather than via CREATE EXTENSION
\echo Use "CREATE EXTENSION tfp_mot_fdw" to load this file. \quit

-- FDW name in pg_foreign_data_wrapper is `tfp_mot_fdw` (not `mot_fdw`)
-- to avoid colliding with the openGauss kernel's pre-baked
-- `mot_fdw_*` pg_proc rows that crash the loader in this env.
-- The harness's run.sh stage 7b creates a `mot_server` pointing at
-- this `tfp_mot_fdw` FDW.
CREATE FUNCTION pg_catalog.tfp_mot_fdw_handler()
RETURNS fdw_handler
AS 'MODULE_PATHNAME'
LANGUAGE C STRICT NOT FENCED;

CREATE FUNCTION tfp_mot_fdw_validator(text[], oid)
RETURNS void
AS 'MODULE_PATHNAME'
LANGUAGE C STRICT NOT FENCED;

CREATE FOREIGN DATA WRAPPER tfp_mot_fdw
  HANDLER tfp_mot_fdw_handler
  VALIDATOR tfp_mot_fdw_validator;
