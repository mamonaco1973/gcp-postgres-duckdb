-- =============================================================================
-- sas_fdw regression test.  Reads the sample files in test/data/sas7bdat
-- and test/data/xpt (relative to this extension's source).
-- Absolute paths are masked so the expected output is machine independent.
-- =============================================================================
\getenv abs_srcdir PG_ABS_SRCDIR
\set datadir :abs_srcdir '/test/data/sas7bdat'
\set xptdir :abs_srcdir '/test/data/xpt'
SET timezone = 'UTC';
SET datestyle = 'ISO, YMD';
SET extra_float_digits = 0;
SET intervalstyle = 'postgres';

CREATE EXTENSION sas_fdw;

-- EXPLAIN without machine-specific paths
CREATE FUNCTION explain_masked(q text) RETURNS SETOF text LANGUAGE plpgsql AS $$
DECLARE l text;
BEGIN
  FOR l IN EXECUTE 'EXPLAIN (COSTS OFF) ' || q LOOP
    RETURN NEXT regexp_replace(l, 'SAS File: .*/', 'SAS File: .../');
  END LOOP;
END $$;

-- -----------------------------------------------------------------------------
-- Options
-- -----------------------------------------------------------------------------
CREATE SERVER bad FOREIGN DATA WRAPPER sas_fdw;                         -- no directory
CREATE SERVER bad FOREIGN DATA WRAPPER sas_fdw OPTIONS (directory 'rel/dir');
CREATE SERVER bad FOREIGN DATA WRAPPER sas_fdw OPTIONS (directory '/tmp', nope 'x');
CREATE SERVER sas_files FOREIGN DATA WRAPPER sas_fdw OPTIONS (directory :'datadir');
CREATE FOREIGN TABLE bad (x int) SERVER sas_files;                      -- no filename
CREATE FOREIGN TABLE bad (x int) SERVER sas_files OPTIONS (filename '../etc/passwd');
CREATE FOREIGN TABLE bad (x int) SERVER sas_files OPTIONS (filename 'iris.sas7bdat', blank_as_null 'maybe');
CREATE FOREIGN TABLE bad (x int OPTIONS (nope 'x')) SERVER sas_files OPTIONS (filename 'iris.sas7bdat');

-- -----------------------------------------------------------------------------
-- IMPORT FOREIGN SCHEMA: one table per file; bad files skipped with a warning
-- -----------------------------------------------------------------------------
CREATE SCHEMA sas;
IMPORT FOREIGN SCHEMA ignored FROM SERVER sas_files INTO sas;
SELECT count(*) AS tables FROM information_schema.foreign_tables
 WHERE foreign_table_schema = 'sas';
\d sas.iris
\d sas.max_sas_date

CREATE SCHEMA only_some;
IMPORT FOREIGN SCHEMA x LIMIT TO (iris, dates_null, no_such_file)
  FROM SERVER sas_files INTO only_some;
SELECT foreign_table_name FROM information_schema.foreign_tables
 WHERE foreign_table_schema = 'only_some' ORDER BY 1;
CREATE SCHEMA all_but;
IMPORT FOREIGN SCHEMA x EXCEPT (iris, corrupt, zero_variables)
  FROM SERVER sas_files INTO all_but;
SELECT count(*) FROM information_schema.foreign_tables
 WHERE foreign_table_schema = 'all_but';
IMPORT FOREIGN SCHEMA x FROM SERVER sas_files INTO only_some OPTIONS (nope 'x');

-- -----------------------------------------------------------------------------
-- Values
-- -----------------------------------------------------------------------------
SELECT * FROM sas.iris LIMIT 3;
SELECT species, count(*), round(avg(sepal_length)::numeric, 3) AS avg_sepal
  FROM sas.iris GROUP BY 1 ORDER BY 1;
SELECT count(*) FROM sas.iris;                          -- reads one column only
SELECT count(*) FROM sas.zero_rows;
SELECT * FROM sas.zero_rows;
SELECT * FROM sas.dates_null;
SELECT * FROM sas.max_sas_date;
SELECT date, date9, date11 FROM sas.date_format_date ORDER BY date LIMIT 4;
SELECT mmddyy, mmddyy10 FROM sas.date_format_mmddyy ORDER BY 1 LIMIT 3;
SELECT pg_typeof(time) AS type, min(time), max(time)
  FROM sas.date_format_time GROUP BY 1;                 -- durations past 24:00
SELECT * FROM sas.missing_test;                         -- . and .A-.Z are NULL
SELECT x, x IS NULL AS is_null FROM sas."tagged-na";
SELECT * FROM sas.charset_sjis LIMIT 2;
SELECT * FROM sas.charset_wcyr LIMIT 2;
SELECT id, category FROM sas.compression_type_0x02 ORDER BY id;
SELECT count(*) FROM sas.compression_type_0x0d;

-- -----------------------------------------------------------------------------
-- Planning: exact row counts from the header, projection, EXPLAIN
-- -----------------------------------------------------------------------------
SELECT explain_masked('SELECT * FROM sas.iris WHERE species = ''setosa''');
CREATE FUNCTION plan_rows(q text) RETURNS int LANGUAGE plpgsql AS $$
DECLARE j json;
BEGIN
  EXECUTE 'EXPLAIN (FORMAT JSON) ' || q INTO j;
  RETURN (j -> 0 -> 'Plan' ->> 'Plan Rows')::int;
END $$;
SELECT plan_rows('SELECT * FROM sas.iris') AS iris_rows,         -- 150 in the file
       plan_rows('SELECT * FROM sas.test1') AS test1_rows,       -- 10
       plan_rows('SELECT * FROM sas.zero_rows') AS zero_rows;    -- clamped to 1

-- -----------------------------------------------------------------------------
-- Transport files (.xpt): version 5 (pandas' NHANES samples) and version 8
-- (long names, dates); no row count in the header
-- -----------------------------------------------------------------------------
CREATE SERVER xpt_files FOREIGN DATA WRAPPER sas_fdw OPTIONS (directory :'xptdir');
CREATE SCHEMA xpt;
IMPORT FOREIGN SCHEMA x FROM SERVER xpt_files INTO xpt;   -- two data sets: skipped
SELECT foreign_table_name FROM information_schema.foreign_tables
 WHERE foreign_table_schema = 'xpt' ORDER BY 1;
\d xpt.dates_v8
SELECT * FROM xpt.dates_v8;
SELECT count(*) FROM xpt.drxfcd_g;                       -- parses one variable
SELECT plan_rows('SELECT * FROM xpt.drxfcd_g') AS estimated;  -- from the size
SELECT drxfdcd, drxfcsd FROM xpt.drxfcd_g ORDER BY drxfdcd DESC LIMIT 2;
SELECT * FROM xpt.drxfcd_g OFFSET 7616;                  -- past several batches
SELECT count(*), sum(seqn), count(ssxhe1) FROM xpt.sshsv1_a;
SELECT seqn, paxstat, paxinten FROM xpt.paxraw_d_short LIMIT 3;

-- -----------------------------------------------------------------------------
-- Joins and rescans
-- -----------------------------------------------------------------------------
SELECT a.species, count(*)
  FROM sas.iris a JOIN only_some.iris b USING (sepal_length, sepal_width, petal_length, petal_width, species)
 GROUP BY 1 ORDER BY 1;
SET enable_hashjoin = off;
SET enable_mergejoin = off;
SET enable_material = off;
SELECT count(*) FROM sas.dates_null d, sas.iris i WHERE i.species = 'setosa';
RESET enable_hashjoin;
RESET enable_mergejoin;
RESET enable_material;

-- -----------------------------------------------------------------------------
-- Manual tables: other column types, sas_name mapping, conversions
-- -----------------------------------------------------------------------------
CREATE FOREIGN TABLE typed (
  len   numeric(4,1) OPTIONS (sas_name 'Sepal_Length'),
  len10 int OPTIONS (sas_name 'Petal_Length'),
  sp    varchar(10) OPTIONS (sas_name 'Species'),
  short varchar(3)  OPTIONS (sas_name 'Species')
) SERVER sas_files OPTIONS (filename 'iris.sas7bdat');
SELECT len, sp FROM typed LIMIT 2;
SELECT len10 FROM typed LIMIT 1;                         -- 1.4 is not an int
SELECT short FROM typed LIMIT 1;                         -- too long for varchar(3)

CREATE FOREIGN TABLE retyped_dates (
  as_text  text        OPTIONS (sas_name 'datecol'),
  as_ts    timestamptz OPTIONS (sas_name 'datecol'),
  dt_date  date        OPTIONS (sas_name 'datetimecol'),
  dt_text  text        OPTIONS (sas_name 'datetimecol'),
  raw      float8      OPTIONS (sas_name 'datecol')
) SERVER sas_files OPTIONS (filename 'dates_null.sas7bdat');
SELECT * FROM retyped_dates;

CREATE FOREIGN TABLE as_time (t time OPTIONS (sas_name 'TIME'))
  SERVER sas_files OPTIONS (filename 'date_format_time.sas7bdat');
SELECT count(*) FROM as_time;                            -- only the row count
SELECT * FROM as_time;                                   -- > 24:00 does not fit time

CREATE FOREIGN TABLE missing_col (nope int)
  SERVER sas_files OPTIONS (filename 'iris.sas7bdat');
SELECT * FROM missing_col;
SELECT count(*) FROM missing_col;                        -- not read: no error

-- blank SAS strings: NULL by default, '' with blank_as_null 'false'
CREATE FOREIGN TABLE blanks_kept (id float8, payload_to_update text)
  SERVER sas_files OPTIONS (filename 'compression_type_0x02.sas7bdat', blank_as_null 'false');
SELECT 'default' AS setting,
       count(*) FILTER (WHERE payload_to_update IS NULL) AS nulls,
       count(*) FILTER (WHERE payload_to_update = '') AS empty
  FROM sas.compression_type_0x02
UNION ALL
SELECT 'blank_as_null false',
       count(*) FILTER (WHERE payload_to_update IS NULL),
       count(*) FILTER (WHERE payload_to_update = '')
  FROM blanks_kept;

-- -----------------------------------------------------------------------------
-- Errors reading files (messages contain paths: show the SQLSTATE only)
-- -----------------------------------------------------------------------------
CREATE FOREIGN TABLE no_file (x int)
  SERVER sas_files OPTIONS (filename 'does_not_exist.sas7bdat');
CREATE FOREIGN TABLE broken (x int)
  SERVER sas_files OPTIONS (filename 'corrupt.sas7bdat');
CREATE FUNCTION sqlstate_of(q text) RETURNS text LANGUAGE plpgsql AS $$
BEGIN EXECUTE q; RETURN 'no error';
EXCEPTION WHEN OTHERS THEN RETURN SQLSTATE;
END $$;
SELECT sqlstate_of('SELECT * FROM no_file') AS missing_file,
       sqlstate_of('SELECT * FROM broken') AS corrupt_file;

-- -----------------------------------------------------------------------------
-- ANALYZE
-- -----------------------------------------------------------------------------
ANALYZE sas.iris;
SELECT attname, n_distinct FROM pg_stats
 WHERE schemaname = 'sas' AND tablename = 'iris' AND attname = 'species';

-- -----------------------------------------------------------------------------
-- Privileges: setting paths needs pg_read_server_files; reading needs SELECT
-- -----------------------------------------------------------------------------
CREATE ROLE sas_fdw_reader;
CREATE ROLE sas_fdw_owner;
GRANT USAGE ON FOREIGN SERVER sas_files TO sas_fdw_owner;
GRANT CREATE ON SCHEMA public TO sas_fdw_owner;
CREATE SCHEMA owner_import AUTHORIZATION sas_fdw_owner;
SET ROLE sas_fdw_owner;
CREATE FOREIGN TABLE own_try (x int) SERVER sas_files OPTIONS (filename 'iris.sas7bdat');
IMPORT FOREIGN SCHEMA x LIMIT TO (iris) FROM SERVER sas_files INTO owner_import;
RESET ROLE;
GRANT pg_read_server_files TO sas_fdw_owner;
SET ROLE sas_fdw_owner;
CREATE FOREIGN TABLE own_ok (species text OPTIONS (sas_name 'Species'))
  SERVER sas_files OPTIONS (filename 'iris.sas7bdat');
SELECT count(DISTINCT species) FROM own_ok;
RESET ROLE;
GRANT USAGE ON SCHEMA sas TO sas_fdw_reader;
GRANT SELECT ON sas.iris TO sas_fdw_reader;
SET ROLE sas_fdw_reader;
SELECT count(*) FROM sas.iris;
SELECT count(*) FROM sas.dates_null;                     -- not granted
RESET ROLE;

-- -----------------------------------------------------------------------------
-- Cleanup
-- -----------------------------------------------------------------------------
DROP OWNED BY sas_fdw_owner, sas_fdw_reader;
DROP ROLE sas_fdw_owner, sas_fdw_reader;
DROP EXTENSION sas_fdw CASCADE;
