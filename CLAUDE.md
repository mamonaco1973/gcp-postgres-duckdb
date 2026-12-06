# CLAUDE.md — gcp-postgres-duckdb

## What This Project Does

One Ubuntu 26.04 GCP VM running PostgreSQL 18 that queries files in `/data`
in place: SAS `.sas7bdat` through **sas_fdw** (this repo's C FDW on
ReadStat) and CSV/Parquet through **pg_duckdb** 1.2.2 (DuckDB 2.0.1).
pgweb 0.17.0 on port 80. Seeded from gcp-postgres (Cloud SQL removed: it
can't load custom C extensions). Single Terraform phase in `01-postgres/`.

## Commands

```bash
./apply.sh             # check_env (gcloud auth + api_setup), terraform apply, validate
./validate.sh          # wait for pgweb, print sign-in fields (password from Secret Manager)
./destroy.sh           # terraform destroy
# on the VM: gcloud compute ssh duckdb-vm --zone us-central1-a
sudo tail -f /root/setup.log                     # boot progress
sudo bash /opt/gcp-postgres-duckdb/01-postgres/bench/run_bench.sh
sudo -u postgres psql -d lab
# extension dev (any box with postgresql-server-dev-18):
cd sas_fdw && ./build_readstat.sh && make && sudo make install && make installcheck
python3 -I sas_fdw/test/compare_pandas.py /data/sas7bdat sas_foreign lab   # vs pandas
```

The VM clones the public repo at boot: push before applying.
`credentials.json` (gitignored) is copied from a sibling gcp-* project.

## Layout

| Path | Purpose |
|---|---|
| `01-postgres/*.tf` | VPC `duckdb-vpc`, subnet, `duckdb-allow-http/ssh`, secret `duckdb-postgres-credentials`, VM `duckdb-vm` (e2-standard-4, 50 GB) |
| `01-postgres/scripts/startup.sh.template` | stage 1: mirror fix, clone, run stage 2; exits if `/root/bootstrap.done` |
| `01-postgres/scripts/setup_server.sh` | stage 2: packages, ReadStat + sas_fdw, pg_duckdb tarball (SHA-256 in `pg_duckdb.sha256`), /data, conf, bench files, DB, regression self-check, pgweb last |
| `01-postgres/scripts/make_views.sh` | typed pg_duckdb views per CSV/Parquet file (shell, not SQL: see below) |
| `01-postgres/sql/01-database.sql` | db `lab`, extensions, servers `sas_files` (/data/sas7bdat) and `sas_bench` (/data/bench), IMPORT into `sas_foreign`, a view per table in `sas` (+ `bench.lineitem_sas`): pgweb's sidebar hides foreign tables |
| `01-postgres/bench/` | `lineitem_to_sas.c` (ReadStat writer), `run_bench.sh` |
| `01-postgres/data/` | samples + `NOTICE.md` files + `licenses/` |
| `sas_fdw/` | `src/sas_fdw.c`, `sql/` + `expected/` (pg_regress), `test/compare_pandas.py`, `build_readstat.sh` |

## sas_fdw design (verified in Docker, Ubuntu 26.04 / PG 18.6)

- ReadStat pinned to dev `0fc1b47` (static, PIC, symbols hidden). Release
  1.1.8/1.1.9 can't read the 4 `compression_type_*` samples (moved rows).
  Dev reports formats with a trailing dot (`DATE9.`): sas_fdw strips width
  and dot before matching format names.
- Batches growing 4x from 1024 rows (row_offset + row_limit), appended to a
  tuplestore; never read the tuplestore past its end (an EOF read pointer
  ignores later appends). EOF = short batch: with a row limit set,
  ReadStat's metadata row_count reports the LIMIT, not the file's rows.
- count(*) (no column needed) = header row count, no parse.
- Read tuplestore tuples in the scan's long-lived context: IterateForeignScan
  runs in the per-tuple context, and a spilled tuplestore pallocs the
  returned tuple there; the minimal slot then frees it twice (heap
  corruption, segfault seen in planning of the NEXT query).
- One SAS variable can feed several columns (`next_same` chain).
- TIME formats -> interval (sample has 99:48:00 and negative durations).
- Callbacks never ereport; interrupts polled in the I/O update hook (per
  page) and per row. Files via OpenTransientFile.
- Results: regression passes; compare_pandas 34/34 tables pandas can read
  match cell for cell; cancel at 1.005 s; RSS/fds flat over repeated scans;
  truncated/garbled files error cleanly; TPC-H SF1 numbers match.

## pg_duckdb facts

- No PGDG package for resolute; release tarball works (statically linked).
- DuckDB in the server has no HOME: `duckdb.extension_directory` in conf, and
  `SET home_directory` via `duckdb.raw_query` before INSTALL (tpch).
- DuckDB execution is refused inside PL/pgSQL, and any statement touching
  duckdb.query() runs wholly in DuckDB (DuckDB's format() semantics), so
  view generation is a shell script reading DESCRIBE.
- Non-superusers need `duckdb.postgres_role` + pg_read_server_files +
  pg_write_server_files for local files; hence pgweb logs in as postgres.
  `enable_external_access=false` + `allowed_directories='/data/'` (in
  `conf.d/lockdown.conf`, applied after bench generation) binds superusers too.
- `read_stat` (DuckDB community ext) only has a genuine DuckDB 1.5.5 build;
  quadratic per-chunk re-parse (21 s / 1M rows). Not used.
- Mixed queries (sas_fdw table + DuckDB view) work; PostgreSQL plans them.

## Code Commenting Standards

- Comment lines ≤ 80 characters; comment the why, not the what.
- 80-wide `# ====` / `# ----` headers in `.tf`, `.sh`, `.py`; C follows
  PostgreSQL style (tabs, `/* */` block comments).
- Shell: `set -euo pipefail`; idempotent where possible.
