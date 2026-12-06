-- =============================================================================
-- FILE: queries.sql   ("Try it"; also in README.md)
-- =============================================================================
-- Run in pgweb (database lab). Every table here is virtual: the files in
-- /data are read on every query; nothing was loaded except
-- bench.lineitem_native. The schemas sas, xpt, csv and parquet hold the same
-- tables (TPC-H, CDISC pilot ADaM, penguins), each read from its own format.
-- =============================================================================

-- -----------------------------------------------------------------------------
-- 1. Which files became tables
-- -----------------------------------------------------------------------------
SELECT table_schema, count(*) AS tables
FROM information_schema.tables
WHERE table_schema IN ('sas', 'xpt', 'csv', 'parquet', 'bench')
GROUP BY 1
ORDER BY 1;

-- -----------------------------------------------------------------------------
-- 2. The same table in four formats: identical answers
-- -----------------------------------------------------------------------------
SELECT 'sas' AS format, count(*), round(sum(o_totalprice)::numeric, 2) AS total,
       min(o_orderdate), max(o_orderdate) FROM sas.orders
UNION ALL
SELECT 'xpt', count(*), round(sum(o_totalprice)::numeric, 2),
       min(o_orderdate), max(o_orderdate) FROM xpt.orders
UNION ALL
SELECT 'csv', count(*), round(sum(o_totalprice)::numeric, 2),
       min(o_orderdate), max(o_orderdate) FROM csv.orders
UNION ALL
SELECT 'parquet', count(*), round(sum(o_totalprice)::numeric, 2),
       min(o_orderdate), max(o_orderdate) FROM parquet.orders;

-- -----------------------------------------------------------------------------
-- 3. One join across all four formats (TPC-H Q5: revenue by nation, Asia,
--    1994)
-- -----------------------------------------------------------------------------
SELECT n.n_name, round(sum(l.l_extendedprice * (1 - l.l_discount))) AS revenue
FROM parquet.lineitem l
JOIN sas.orders o     ON o.o_orderkey = l.l_orderkey
JOIN xpt.customer c   ON c.c_custkey = o.o_custkey
JOIN csv.nation n     ON n.n_nationkey = c.c_nationkey
JOIN csv.region r     ON r.r_regionkey = n.n_regionkey
WHERE r.r_name = 'ASIA'
  AND o.o_orderdate >= date '1994-01-01' AND o.o_orderdate < date '1995-01-01'
GROUP BY 1
ORDER BY 2 DESC;

-- -----------------------------------------------------------------------------
-- 4. Clinical trial data (CDISC pilot): subjects per arm, from the original
--    .xpt; SAS dates arrive as date
-- -----------------------------------------------------------------------------
SELECT trt01a AS arm, count(*) AS subjects, round(avg(age)::numeric, 1) AS avg_age,
       min(trtsdt) AS first_dose, max(trtedt) AS last_dose
FROM xpt.adsl
GROUP BY 1
ORDER BY 1;

-- Most common adverse events, placebo vs xanomeline (subjects with the event)
SELECT aedecod AS event,
       count(DISTINCT usubjid) FILTER (WHERE trta = 'Placebo') AS placebo,
       count(DISTINCT usubjid) FILTER (WHERE trta <> 'Placebo') AS xanomeline
FROM sas.adae
GROUP BY 1
ORDER BY 3 DESC
LIMIT 5;

-- -----------------------------------------------------------------------------
-- 5. SAS labels travel with the columns (sas_fdw column options)
-- -----------------------------------------------------------------------------
SELECT a.attname AS column_name, format_type(a.atttypid, a.atttypmod) AS type,
       (SELECT substr(o, 11) FROM unnest(a.attfdwoptions) o
         WHERE o LIKE 'sas_label=%') AS sas_label
FROM pg_attribute a
WHERE a.attrelid = 'xpt_foreign.adsl'::regclass AND a.attnum > 0
ORDER BY a.attnum;

-- -----------------------------------------------------------------------------
-- 6. The same 6,001,215 rows four ways (compare pgweb's query times)
-- -----------------------------------------------------------------------------
SELECT l_returnflag, l_linestatus, sum(l_quantity), count(*)
FROM bench.lineitem_sas                     -- or lineitem_parquet,
WHERE l_shipdate <= date '1998-09-02'       --    lineitem_csv,
GROUP BY 1, 2                               --    lineitem_native
ORDER BY 1, 2;

-- -----------------------------------------------------------------------------
-- 7. Add your own file: copy it into /data/sas7bdat or /data/xpt on the VM,
--    then (the view is for pgweb's sidebar)
-- -----------------------------------------------------------------------------
IMPORT FOREIGN SCHEMA sas LIMIT TO (my_file) FROM SERVER sas_files INTO sas_foreign;
CREATE VIEW sas.my_file AS SELECT * FROM sas_foreign.my_file;
-- or
IMPORT FOREIGN SCHEMA xpt LIMIT TO (my_file) FROM SERVER xpt_files INTO xpt_foreign;
CREATE VIEW xpt.my_file AS SELECT * FROM xpt_foreign.my_file;
