# PostgreSQL on GCP: Query SAS, XPT, CSV and Parquet Files in Place

Point PostgreSQL at a directory of files and query them as tables, without
loading anything:

- **SAS data files and SAS transport files** (`x.sas7bdat` → table `sas.x`,
  `y.xpt` → table `xpt.y`) through **`sas_fdw`**, a C foreign-data wrapper
  built for this lab on the [ReadStat](https://github.com/WizardMac/ReadStat)
  library.
- **CSV and Parquet** through **[pg_duckdb](https://github.com/duckdb/pg_duckdb)**,
  which runs DuckDB inside the PostgreSQL server.

Every query reads the files as they are now. One Ubuntu 26.04 VM runs
PostgreSQL 18 with both extensions, and **pgweb** gives you a browser client.

The sample library holds three datasets, each in all four formats, so
`sas.orders`, `xpt.orders`, `csv.orders` and `parquet.orders` are the same
rows read four ways:

| Dataset | Tables | Rows | Why it's here |
|---|---|---|---|
| **TPC-H**, scale factor 0.1 | `region`, `nation`, `customer`, `supplier`, `part`, `partsupp`, `orders`, `lineitem` | 600K in `lineitem` | a relational schema with keys, dates and money: joins across formats make sense |
| **CDISC pilot ADaM** | `adsl` (subjects), `adae` (adverse events), `advs` (vital signs), `adtte` (time to event) | 32K in `advs` | real SAS-world data: a de-identified clinical trial, with SAS labels and date formats; the `.xpt` files are the published originals |
| **Palmer penguins** | `penguins` | 344 | small and familiar |

| Piece | Where | Role |
|---|---|---|
| **duckdb-vm** | `duckdb-subnet`, public IP | Ubuntu 26.04, `e2-standard-4`, 50 GB, `us-central1-a`; PostgreSQL 18 (localhost only), pgweb 0.17.0 on port 80 |
| **sas_fdw** | in PostgreSQL | this repo's `sas_fdw/`: `IMPORT FOREIGN SCHEMA` makes one foreign table per `.sas7bdat` or `.xpt` file |
| **pg_duckdb 1.2.2** | in PostgreSQL | DuckDB 2.0.1: `read_csv()`, `read_parquet()`; one typed view per file |
| **/data** | the VM's disk | the sample library, built at boot in `sas7bdat/`, `xpt/`, `csv/` and `parquet/`, plus a 6M-row TPC-H `lineitem` in `bench/` as SAS, Parquet and CSV |
| **Secret Manager** | global | `duckdb-postgres-credentials`: the `postgres` user and password |

## Architecture

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="architecture-dark.svg">
  <img alt="A browser reaches duckdb-vm, an Ubuntu 26.04 VM with a public IP, over HTTP on port 80, where pgweb runs. At boot the VM clones this repository and downloads ReadStat, pg_duckdb, pgweb and the CDISC pilot clinical data from GitHub. pgweb connects to PostgreSQL 18 on the same VM (localhost, database lab). Two extensions load in PostgreSQL: sas_fdw, a C foreign-data wrapper built on ReadStat, presents each .sas7bdat and .xpt file as a foreign table; pg_duckdb runs DuckDB inside the server and presents each CSV and Parquet file as a view. Both read the files in /data on the VM disk: a sample library built at boot (TPC-H, CDISC clinical data and penguins, each in all four formats) and a 6-million-row TPC-H lineitem table in SAS, Parquet and CSV form. The postgres password is in Secret Manager." src="architecture-light.svg">
</picture>

Regenerate with `python3 make_diagram.py`.

- **`01-postgres/`** is the whole stack: the VPC (`duckdb-vpc`) with
  `duckdb-subnet` (10.0.0.0/24), two firewall rules, the secret and the VM.
  PostgreSQL runs on the VM, not Cloud SQL: Cloud SQL can't load custom C
  extensions.
- **`sas_fdw/`** is the extension: `src/sas_fdw.c`, its regression test
  (`make installcheck`, edge-case files in `test/data/`) and
  `build_readstat.sh`.
- **`01-postgres/scripts/make_library.sh`** builds the sample library at
  boot; **`01-postgres/tools/sasconv.c`** is the ReadStat-based converter it
  uses to write `.sas7bdat` and `.xpt` (DuckDB can't). Sources and licences
  are in `01-postgres/data/NOTICE.md`.

## Why a C extension for SAS

DuckDB has a community extension for SAS files, `read_stat`, and pg_duckdb
can load community extensions. It was the first thing tried. On this stack
(pg_duckdb 1.2.2, DuckDB 2.0.1, December 2026) it doesn't hold up:

- **No build for DuckDB 2.0.** The only real `read_stat` build is for DuckDB
  1.5.5; the download offered for 2.0.1 is that same file and won't load. No
  pg_duckdb release embeds DuckDB 1.5.x. It can be rebuilt from source
  against DuckDB's stable C API, but then it's an unsigned extension you
  maintain.
- **Slow, and quadratic.** It restarts ReadStat for every 2,048-row chunk
  DuckDB asks for, and ReadStat reads and skips every row before the start
  of the chunk. 1 million rows took 21 s for any query; 6 million rows,
  minutes.
- **Dates come out as numbers** with a current ReadStat, whose format names
  gained a trailing dot (`DATE9.`) that `read_stat` doesn't match.
- **Permissions.** A non-superuser needs `pg_read_server_files` and
  `pg_write_server_files` to read local files through pg_duckdb.

`sas_fdw` reads each file once, only the columns a query uses, with types
taken from the SAS formats, and a plain `SELECT` grant is enough to query
it. CSV and Parquet stay with pg_duckdb, which handles them well.

## How it works

### SAS and XPT files: sas_fdw

```
SELECT ... FROM sas.adsl
  └─ view sas.adsl (SELECT * FROM sas_foreign.adsl)
       └─ foreign table sas_foreign.adsl (columns typed from the SAS formats)
            └─ sas_fdw ── ReadStat (C, linked in) ── /data/sas7bdat/adsl.sas7bdat

SELECT ... FROM xpt.adsl    (the same, from /data/xpt/adsl.xpt via xpt_foreign)
```

- **One table per file.** `IMPORT FOREIGN SCHEMA any FROM SERVER sas_files
  INTO sas_foreign` lists the server's `directory` and creates a table per
  `*.sas7bdat` and `*.xpt`, named after the file (lowercased). `LIMIT TO
  (x, y)` and `EXCEPT` work on those names. A file that can't be read is
  skipped with a warning; the rest are imported. The lab has one server per
  directory: `sas_files` (`/data/sas7bdat`) into `sas_foreign`, `xpt_files`
  (`/data/xpt`) into `xpt_foreign`.
- **Transport files (`.xpt`)**, versions 5 and 8, are the format the FDA
  and CDC publish data in. Their header has no row count, so `count(*)`
  parses one column and the planner estimates rows from the file size. A
  transport file can hold several data sets; sas_fdw reads files with one
  and IMPORT skips the others with a warning. Numbers are IBM floating
  point (up to about 7e75), which ReadStat converts.
- **Types from the formats.** SAS has only numbers and strings; a number is
  a date only by its display format. `DATE`-family formats (`DATE9.`,
  `MMDDYY10.`, `E8601DA.`, …) become `date`, `DATETIME`-family `timestamp`,
  `TIME`-family `interval` (SAS uses TIME formats for durations past 24
  hours too), other numbers `double precision`, strings `text`. Missing
  values (`.` and `.A`–`.Z`) are `NULL`; so are blank strings unless the
  table or server sets `blank_as_null 'false'`. Every SAS encoding ReadStat
  knows is converted to UTF-8; `encoding` overrides the file's.
- **Your own types.** You can also `CREATE FOREIGN TABLE` by hand with other
  types (`int`, `numeric(10,2)`, `varchar(n)`, `timestamptz`, …) and
  `OPTIONS (sas_name 'Var')` to map columns. A value that doesn't fit is an
  error naming the column and row, never a silent change.
- **Reading.** A scan parses only the columns the query uses, in batches
  that grow 4× (1,024 rows, then 4,096, …) into a tuplestore, so
  `LIMIT 100` (what pgweb's table view runs) parses about a thousand rows,
  not the whole file. `count(*)` reads the row count from the `.sas7bdat`
  header. The planner gets the exact row count too. `ANALYZE` works.
- **Safety.** ReadStat's callbacks never throw PostgreSQL errors: an error
  is recorded and raised after ReadStat has cleaned up. Query cancel is
  checked once per page and once per row. Setting `directory` or `filename`
  needs `pg_read_server_files`, as with file_fdw; reading a table needs only
  `SELECT` on it.

### CSV and Parquet: pg_duckdb

`read_csv('/data/csv/x.csv')` and `read_parquet(...)` return one
`duckdb.row` column. `01-postgres/scripts/make_views.sh` asks DuckDB to
`DESCRIBE` each file and creates a view that casts every column
(`r['species']::text AS species`), so pgweb and joins see real columns. It
is a script, not a SQL function: pg_duckdb refuses DuckDB queries inside
PL/pgSQL. CSV files read `NA` and empty fields as `NULL`.

DuckDB's file access is locked to `/data` (`duckdb.enable_external_access =
false`, `duckdb.allowed_directories = '/data/'`), for superusers too.

## How it boots

1. Terraform builds the VPC, subnet, firewall rules, a 24-character
   password in Secret Manager and the VM.
2. The startup script points apt's security updates at the regional GCE
   mirror, clones this repository to `/opt/gcp-postgres-duckdb` and runs
   `01-postgres/scripts/setup_server.sh` (output in `/root/setup.log`):
   1. installs PostgreSQL 18, its server headers and build tools;
   2. builds ReadStat (pinned commit) and `sas_fdw`;
   3. installs pg_duckdb 1.2.2 from its release tarball, after checking its
      SHA-256 (there's no Ubuntu 26.04 package);
   4. builds the sample library (`make_library.sh`): DuckDB generates
      TPC-H and loads penguins; the CDISC `.xpt` files are downloaded from a
      pinned commit and checksum-verified; DuckDB writes every table as CSV
      and Parquet, and `sasconv` writes `.sas7bdat` and `.xpt`. All of it
      lands in `/data`, root-owned and read-only;
   5. generates TPC-H `lineitem` at scale factor 1 (6,001,215 rows) with
      DuckDB and writes it to `/data/bench` as Parquet, CSV and SAS;
   6. creates database `lab`: both extensions, the SAS and XPT foreign
      tables (in `sas_foreign` and `xpt_foreign`, each with a view in `sas`
      or `xpt` for pgweb), the CSV/Parquet views, and `bench.lineitem_native`, a real copy of
      `lineitem` for comparison;
   7. runs `sas_fdw`'s regression test against the server (result in
      `/root/sas_fdw_test.result`);
   8. starts pgweb 0.17.0 on port 80, last.
3. About 5 minutes in all. GCE runs the startup script on every boot; it
   exits at once when `/root/bootstrap.done` exists.

## Firewall rules

```
internet ─80, 22─▶ duckdb-vm (PostgreSQL on localhost only)
```

| Rule | Port | Applies to |
|---|---|---|
| `duckdb-allow-http` | tcp 80 | duckdb-vm |
| `duckdb-allow-ssh` | tcp 22 | duckdb-vm |

Both allow `0.0.0.0/0`. Every name starts with `duckdb-`, so this lab can
share a project with gcp-postgres.

## Prerequisites

* [A Google Cloud Account](https://console.cloud.google.com/)
* [Install gcloud CLI](https://cloud.google.com/sdk/docs/install)
* [Install Terraform](https://developer.hashicorp.com/terraform/install)
* [Install jq](https://jqlang.github.io/jq/download/)

Put a service account key in the repository root as `credentials.json`.
Terraform uses it, and `check_env.sh` activates it and runs `api_setup.sh`,
which enables the APIs the build needs. If this is your first time watching
our content, we recommend starting with this video:
[GCP + Terraform: Easy Setup](https://youtu.be/3spJpYX4f7I).

## Deploy

```bash
git clone https://github.com/mamonaco1973/gcp-postgres-duckdb.git
cd gcp-postgres-duckdb
./apply.sh       # one phase: VPC, firewall, secret, VM
```

Everything deploys to `us-central1`. `apply.sh` ends by running
`validate.sh`, which waits for pgweb to answer (up to 20 minutes), reads the
password from Secret Manager, and prints the fields for pgweb's sign-in form:

```
========================================
BUILD VALIDATION RESULTS
========================================

NOTE: pgweb URL:         http://203.0.113.10/

NOTE: Host:              localhost
NOTE: Port:              5432
NOTE: Database:          lab
NOTE: Username:          postgres
NOTE: Password:          <24-character generated password>
NOTE: SSL mode:          disable

NOTE: VM SSH:            gcloud compute ssh duckdb-vm --zone us-central1-a
```

`localhost` is right: pgweb runs on the VM, next to PostgreSQL. Run
`./validate.sh` again any time to reprint them.

## Try it

Open the pgweb URL, sign in with the values above, and browse the `sas`,
`xpt`, `csv`, `parquet` and `bench` schemas, or run these from the
**Query** tab (all in `01-postgres/sql/queries.sql`):

1. **The same table in four formats.** `sas.orders` reads a `.sas7bdat`,
   `xpt.orders` a transport file, the others CSV and Parquet through
   DuckDB. The answers are identical.

   ```sql
   SELECT 'sas' AS format, count(*), round(sum(o_totalprice)::numeric, 2) AS total FROM sas.orders
   UNION ALL SELECT 'xpt', count(*), round(sum(o_totalprice)::numeric, 2) FROM xpt.orders
   UNION ALL SELECT 'csv', count(*), round(sum(o_totalprice)::numeric, 2) FROM csv.orders
   UNION ALL SELECT 'parquet', count(*), round(sum(o_totalprice)::numeric, 2) FROM parquet.orders;
   ```

2. **One join across all four formats** (TPC-H Q5, revenue by nation).

   ```sql
   SELECT n.n_name, round(sum(l.l_extendedprice * (1 - l.l_discount))) AS revenue
   FROM parquet.lineitem l
   JOIN sas.orders o   ON o.o_orderkey = l.l_orderkey
   JOIN xpt.customer c ON c.c_custkey = o.o_custkey
   JOIN csv.nation n   ON n.n_nationkey = c.c_nationkey
   JOIN csv.region r   ON r.r_regionkey = n.n_regionkey
   WHERE r.r_name = 'ASIA'
     AND o.o_orderdate >= date '1994-01-01' AND o.o_orderdate < date '1995-01-01'
   GROUP BY 1
   ORDER BY 2 DESC;
   ```

3. **Clinical trial data**, straight from the published `.xpt` files. SAS
   dates arrive as `date`.

   ```sql
   SELECT trt01a AS arm, count(*) AS subjects, round(avg(age)::numeric, 1) AS avg_age,
          min(trtsdt) AS first_dose, max(trtedt) AS last_dose
   FROM xpt.adsl
   GROUP BY 1
   ORDER BY 1;

   SELECT aedecod AS event,
          count(DISTINCT usubjid) FILTER (WHERE trta = 'Placebo') AS placebo,
          count(DISTINCT usubjid) FILTER (WHERE trta <> 'Placebo') AS xanomeline
   FROM sas.adae
   GROUP BY 1
   ORDER BY 3 DESC
   LIMIT 5;
   ```

4. **SAS labels travel with the columns.** `IMPORT FOREIGN SCHEMA` keeps
   each variable's SAS name, format and label as column options
   (`\d xpt_foreign.adsl` in psql shows them too).

   ```sql
   SELECT a.attname AS column_name, format_type(a.atttypid, a.atttypmod) AS type,
          (SELECT substr(o, 11) FROM unnest(a.attfdwoptions) o
            WHERE o LIKE 'sas_label=%') AS sas_label
   FROM pg_attribute a
   WHERE a.attrelid = 'xpt_foreign.adsl'::regclass AND a.attnum > 0
   ORDER BY a.attnum;
   ```

5. **The same 6 million rows four ways.** Run it on `bench.lineitem_sas`,
   `bench.lineitem_parquet`, `bench.lineitem_csv` and
   `bench.lineitem_native` and compare the times pgweb shows.

   ```sql
   SELECT l_returnflag, l_linestatus, sum(l_quantity), count(*)
   FROM bench.lineitem_sas
   WHERE l_shipdate <= date '1998-09-02'
   GROUP BY 1, 2
   ORDER BY 1, 2;
   ```

6. **Add your own file.** Copy a `.sas7bdat` to `/data/sas7bdat` (or an
   `.xpt` to `/data/xpt`) on the VM (`gcloud compute scp`, then `sudo
   install -m 0644 ...`), then in pgweb:

   ```sql
   IMPORT FOREIGN SCHEMA sas LIMIT TO (my_file) FROM SERVER sas_files INTO sas_foreign;
   CREATE VIEW sas.my_file AS SELECT * FROM sas_foreign.my_file;
   ```

   For an `.xpt`, use server `xpt_files` and schemas `xpt_foreign` and `xpt`.
   The view is only for pgweb's sidebar, which lists views but not foreign
   tables; the foreign table can be queried directly too.

## Benchmark

`01-postgres/bench/run_bench.sh` on the VM (`sudo bash
/opt/gcp-postgres-duckdb/01-postgres/bench/run_bench.sh`) times four queries
on the 6,001,215-row `lineitem` in each form. Median of 3 runs, ms, on
`duckdb-vm` (`e2-standard-4`):

| Query | sas_fdw (SAS) | pg_duckdb (Parquet) | pg_duckdb (CSV) | native table |
|---|---:|---:|---:|---:|
| `count(*)` | 406 | 78 | 2,297 | 326 |
| aggregate (TPC-H Q1 style) | 7,097 | 245 | 3,077 | 1,627 |
| point lookup (`l_orderkey = 4242`) | 11,951 | 81 | 8,811 | 388 |
| `SELECT * ... LIMIT 100` | 189 | 108 | 443 | 5 |

- **Parquet through pg_duckdb is the fastest file format** for anything
  that scans: columnar, compressed, read by DuckDB's parallel engine.
- **SAS through sas_fdw is linear**: a full scan costs one to two seconds
  per million rows, about what it costs to parse SAS row by row. `LIMIT 100`
  and `count(*)` are quick, because sas_fdw parses in growing batches and
  reads the row count from the header. For heavy repeated querying,
  `CREATE TABLE ... AS SELECT` from the SAS table, or convert it to Parquet.
- **No file format can use an index.** A point lookup scans the whole file;
  only the native table could have an index (this one has none).

## Limits

- **pgweb signs in as `postgres`, a superuser.** A read-only role works for
  the SAS tables (`GRANT SELECT` is enough), but pg_duckdb needs a
  non-superuser to hold `pg_read_server_files` and `pg_write_server_files`
  to read local files. The second lets a role write files as the database's
  OS user with PostgreSQL's own `COPY ... TO`, which DuckDB's `/data`
  lock-down doesn't cover. So there's no safe read-only login for the CSV
  and Parquet views.
- **New files need an import.** A new `.sas7bdat` or `.xpt` needs `IMPORT
  FOREIGN SCHEMA ... LIMIT TO (name)`; a new CSV or Parquet file needs
  `make_views.sh view SCHEMA NAME FILE`. Changed contents need nothing.
- **`sas_fdw` is read-only** and doesn't read SAS catalogs (value labels)
  or transport files holding more than one data set. Its results on the
  test files match pandas' independent SAS and XPT readers for every file
  pandas can read.
- **SAS has two types.** Every SAS number is a double, so integer and
  decimal columns (`o_orderkey`, `o_totalprice`) are `double precision` in
  `sas` and `xpt` but `bigint` and `numeric(15,2)` in `csv` and `parquet`.
  SAS also trims trailing blanks from strings.
- **Floating point.** SAS stores datetimes as seconds in a double, so
  fractional seconds far from 1960 lose precision (a test file's
  `9999-12-29 23:59:59.999` reads as `...59.998993`). Transport files use
  IBM floating point, which can't hold numbers above about 7e75.

## Troubleshooting

| Symptom | Fix |
|---|---|
| `validate.sh` keeps retrying | The VM is still building. `gcloud compute ssh duckdb-vm --zone us-central1-a`, then `sudo tail -f /root/setup.log`. |
| A schema is empty | Read `/root/setup.log`: the import and `make_views.sh` lines name every table and view made. |
| `sas_fdw` misbehaves | `sudo cat /root/sas_fdw_test.result`; the diffs are in `/opt/gcp-postgres-duckdb/sas_fdw/regression.diffs`. |
| "file system operations are disabled by conf" | DuckDB may only read `/data`; put files there. |
| You want a local client | PostgreSQL listens on localhost. On the VM: `sudo -u postgres psql -d lab`. |

## Teardown

```bash
./destroy.sh     # destroys the VM, network, firewall rules and secret
```

## Notes

- **Lab only.** Anyone on the internet can open pgweb's connection page.
  pgweb's own HTTP basic auth (`--auth-user`, `--auth-pass`) isn't turned
  on, so the database password is the only thing in the way, and it crosses
  the internet in plain HTTP. pgweb runs as root.
- SSH is open from anywhere, the database password is in the VM's startup
  script metadata, and the VM runs as the same service account as Terraform
  with the `cloud-platform` scope. Restrict the firewall rules and use a
  narrower VM service account for anything more.
- Sample data: TPC-H generated by DuckDB; CDISC pilot ADaM data from
  phuse-org/phuse-scripts (MIT); Palmer penguins (CC0). `sas_fdw`'s test
  files come from pandas, ReadStat, haven, pyreadstat and parso. See
  `01-postgres/data/NOTICE.md` and `sas_fdw/test/data/NOTICE.md`.
