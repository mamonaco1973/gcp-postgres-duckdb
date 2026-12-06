-- =============================================================================
-- FILE: queries.sql   ("Try it"; also in README.md)
-- =============================================================================
-- Run in pgweb (database lab). Every table here is virtual: the files in
-- /data are read on every query; nothing was loaded except
-- bench.lineitem_native.
-- =============================================================================

-- -----------------------------------------------------------------------------
-- 1. Which files became tables
-- -----------------------------------------------------------------------------
SELECT table_schema, table_type, count(*)
FROM information_schema.tables
WHERE table_schema IN ('sas', 'csv', 'parquet', 'bench')
GROUP BY 1, 2
ORDER BY 1, 2;

-- -----------------------------------------------------------------------------
-- 2. A SAS file as a table: iris.sas7bdat (types come from the SAS formats)
-- -----------------------------------------------------------------------------
SELECT species, count(*), round(avg(sepal_length)::numeric, 2) AS avg_sepal_length
FROM sas.iris
GROUP BY species
ORDER BY species;

-- -----------------------------------------------------------------------------
-- 3. SAS dates, datetimes and durations arrive typed
-- -----------------------------------------------------------------------------
SELECT * FROM sas.dates_null;               -- date, timestamp
SELECT pg_typeof(time), min(time), max(time)
FROM sas.date_format_time
GROUP BY 1;                                 -- TIME formats -> interval (> 24h)

-- -----------------------------------------------------------------------------
-- 4. A CSV and a Parquet file (pg_duckdb)
-- -----------------------------------------------------------------------------
SELECT species, island, count(*), round(avg(body_mass_g)) AS avg_mass_g
FROM csv.penguins
GROUP BY 1, 2
ORDER BY 1, 2;

SELECT l_shipmode, count(*), round(sum(l_extendedprice)) AS revenue
FROM parquet.lineitem_top10000_gzip
GROUP BY 1
ORDER BY 3 DESC;

-- -----------------------------------------------------------------------------
-- 5. SAS and CSV in one query
-- -----------------------------------------------------------------------------
SELECT 'iris (SAS)' AS source, species, count(*) FROM sas.iris GROUP BY 2
UNION ALL
SELECT 'penguins (CSV)', species, count(*) FROM csv.penguins GROUP BY 2
ORDER BY 1, 2;

-- -----------------------------------------------------------------------------
-- 6. The same 6,001,215 rows four ways (compare pgweb's query times)
-- -----------------------------------------------------------------------------
SELECT l_returnflag, l_linestatus, sum(l_quantity), count(*)
FROM bench.lineitem_sas                     -- or lineitem_parquet,
WHERE l_shipdate <= date '1998-09-02'       --    lineitem_csv,
GROUP BY 1, 2                               --    lineitem_native
ORDER BY 1, 2;

-- -----------------------------------------------------------------------------
-- 7. Add your own SAS file: copy it into /data/sas7bdat on the VM, then
-- -----------------------------------------------------------------------------
IMPORT FOREIGN SCHEMA sas LIMIT TO (my_file) FROM SERVER sas_files INTO sas_foreign;
CREATE VIEW sas.my_file AS SELECT * FROM sas_foreign.my_file;  -- for pgweb's sidebar
