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
--   sas_foreign  one foreign table per /data/sas7bdat/*.sas7bdat  (sas_fdw)
--   sas          one view per sas_foreign table (pgweb lists views only)
--   csv          one view per /data/csv/*.csv                     (pg_duckdb)
--   parquet      one view per /data/parquet/*.parquet             (pg_duckdb)
--   bench        TPC-H lineitem, 6M rows, as SAS, Parquet, CSV and a native
--                table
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

-- The foreign tables live in sas_foreign; sas and bench get a plain view
-- over each one, because pgweb's sidebar lists views but not foreign tables.
-- The views add nothing at run time: PostgreSQL inlines them, so sas_fdw
-- still reads only the columns a query uses.
DROP SCHEMA IF EXISTS sas CASCADE;
DROP SCHEMA IF EXISTS sas_foreign CASCADE;
CREATE SCHEMA sas_foreign;
CREATE SCHEMA sas;
CREATE SCHEMA IF NOT EXISTS csv;
CREATE SCHEMA IF NOT EXISTS parquet;
CREATE SCHEMA IF NOT EXISTS bench;

-- The remote schema name is ignored; corrupt.sas7bdat and
-- zero_variables.sas7bdat are skipped with a WARNING (on purpose: they test
-- error handling).
IMPORT FOREIGN SCHEMA sas FROM SERVER sas_files INTO sas_foreign;

DO $$
DECLARE t text;
BEGIN
  FOR t IN SELECT foreign_table_name FROM information_schema.foreign_tables
            WHERE foreign_table_schema = 'sas_foreign' ORDER BY 1 LOOP
    EXECUTE format('CREATE VIEW sas.%I AS SELECT * FROM sas_foreign.%I', t, t);
  END LOOP;
  -- older builds had bench.lineitem_sas as a foreign table
  IF EXISTS (SELECT 1 FROM pg_class
              WHERE oid = to_regclass('bench.lineitem_sas') AND relkind = 'f') THEN
    DROP FOREIGN TABLE bench.lineitem_sas;
  END IF;
END $$;

IMPORT FOREIGN SCHEMA bench LIMIT TO (lineitem) FROM SERVER sas_bench INTO sas_foreign;
ALTER FOREIGN TABLE sas_foreign.lineitem RENAME TO bench_lineitem;
CREATE VIEW bench.lineitem_sas AS SELECT * FROM sas_foreign.bench_lineitem;

SELECT count(*) AS sas_tables FROM information_schema.foreign_tables
 WHERE foreign_table_schema = 'sas_foreign';
