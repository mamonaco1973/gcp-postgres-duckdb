-- =============================================================================
-- FILE: 01-database.sql
-- =============================================================================
-- Database lab, both extensions, the SAS servers and schemas. Run as the
-- postgres superuser after the files are in /data:
--   psql -v postgres_password=... -f 01-database.sql
-- Re-runnable: the SAS schemas are dropped and re-imported, so files added
-- to /data/sas7bdat since the last run appear as tables. (The CSV/Parquet
-- views are made by scripts/make_views.sh, not here.)
--
--   sas      one foreign table per /data/sas7bdat/*.sas7bdat  (sas_fdw)
--   csv      one view per /data/csv/*.csv                     (pg_duckdb)
--   parquet  one view per /data/parquet/*.parquet             (pg_duckdb)
--   bench    TPC-H lineitem, 6M rows, as SAS, Parquet, CSV and a native table
-- =============================================================================

\set ON_ERROR_STOP 1

SELECT 'CREATE DATABASE lab'
WHERE NOT EXISTS (SELECT 1 FROM pg_database WHERE datname = 'lab')
\gexec
SELECT format('ALTER ROLE postgres PASSWORD %L', :'postgres_password') \gexec

\connect lab

CREATE EXTENSION IF NOT EXISTS sas_fdw;
CREATE EXTENSION IF NOT EXISTS pg_duckdb;

-- -----------------------------------------------------------------------------
-- SAS: a server per directory, one foreign table per file
-- -----------------------------------------------------------------------------
DO $$
BEGIN
  IF NOT EXISTS (SELECT 1 FROM pg_foreign_server WHERE srvname = 'sas_files') THEN
    CREATE SERVER sas_files FOREIGN DATA WRAPPER sas_fdw
      OPTIONS (directory '/data/sas7bdat');
  END IF;
  IF NOT EXISTS (SELECT 1 FROM pg_foreign_server WHERE srvname = 'sas_bench') THEN
    CREATE SERVER sas_bench FOREIGN DATA WRAPPER sas_fdw
      OPTIONS (directory '/data/bench');
  END IF;
END $$;

DROP SCHEMA IF EXISTS sas CASCADE;
CREATE SCHEMA sas;
-- The remote schema name is ignored; corrupt.sas7bdat and
-- zero_variables.sas7bdat are skipped with a WARNING (on purpose: they test
-- error handling).
IMPORT FOREIGN SCHEMA sas FROM SERVER sas_files INTO sas;

CREATE SCHEMA IF NOT EXISTS csv;
CREATE SCHEMA IF NOT EXISTS parquet;
CREATE SCHEMA IF NOT EXISTS bench;
DROP FOREIGN TABLE IF EXISTS bench.lineitem_sas;
IMPORT FOREIGN SCHEMA bench LIMIT TO (lineitem) FROM SERVER sas_bench INTO bench;
ALTER FOREIGN TABLE bench.lineitem RENAME TO lineitem_sas;

SELECT count(*) AS sas_tables FROM information_schema.foreign_tables
 WHERE foreign_table_schema = 'sas';
