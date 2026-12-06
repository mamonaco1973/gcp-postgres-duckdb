-- =============================================================================
-- FILE: sas_fdw--1.0.sql
-- =============================================================================
-- Usage:
--   CREATE EXTENSION sas_fdw;
--   CREATE SERVER sas_files FOREIGN DATA WRAPPER sas_fdw
--     OPTIONS (directory '/data/sas7bdat');
--   IMPORT FOREIGN SCHEMA sas FROM SERVER sas_files INTO sas;  -- one table
--                                                              -- per file
-- =============================================================================

\echo Use "CREATE EXTENSION sas_fdw" to load this file. \quit

CREATE FUNCTION sas_fdw_handler()
RETURNS fdw_handler
AS 'MODULE_PATHNAME'
LANGUAGE C STRICT;

CREATE FUNCTION sas_fdw_validator(text[], oid)
RETURNS void
AS 'MODULE_PATHNAME'
LANGUAGE C STRICT;

CREATE FOREIGN DATA WRAPPER sas_fdw
  HANDLER sas_fdw_handler
  VALIDATOR sas_fdw_validator;
