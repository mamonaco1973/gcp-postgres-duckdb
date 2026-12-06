#!/bin/bash
# ==============================================================================
# FILE: setup_server.sh   (stage two of the startup script, run from the clone)
# ==============================================================================
# Builds the lab on one Ubuntu 26.04 VM:
#   1) packages: PostgreSQL 18 + server headers, build tools for ReadStat
#   2) sas_fdw: ReadStat (pinned dev commit, static) + the extension
#   3) pg_duckdb: release tarball, checksum-verified
#   4) /data: the sample files from the repo
#   5) PostgreSQL configuration (pg_duckdb preloaded)
#   6) benchmark files: TPC-H lineitem, 6M rows, as Parquet, CSV and SAS
#   7) lock DuckDB's file access down to /data
#   8) database: extensions, SAS foreign tables, CSV/Parquet views, native
#      copy of lineitem; sas_fdw's regression test as a self-check
#   9) pgweb on port 80 (last: validate.sh waits for it)
#
# Expects POSTGRES_PASSWORD in the environment. Re-runnable: builds are
# skipped when done, the benchmark files are kept, SQL is idempotent.
# ==============================================================================

set -euo pipefail

REPO=$(cd "$(dirname "$0")/../.." && pwd)
SRV="$REPO/01-postgres"
PG_VER=18
PG_CONF_DIR="/etc/postgresql/$PG_VER/main/conf.d"
READSTAT_DIR=/opt/readstat

PG_DUCKDB_VERSION=v1.2.2
PG_DUCKDB_SHA256=$(cat "$SRV/scripts/pg_duckdb.sha256")
PGWEB_VERSION=v0.17.0
BENCH_ROWS=6001215                      # TPC-H scale factor 1

: "${POSTGRES_PASSWORD:?POSTGRES_PASSWORD must be set}"
export DEBIAN_FRONTEND=noninteractive

note() { echo "NOTE: $(date -u +%H:%M:%S) $*"; }

# runs psql as postgres from /tmp (postgres can't read root's cwd)
pg() { (cd /tmp && runuser -u postgres -- psql -X -v ON_ERROR_STOP=1 "$@"); }

# restart PostgreSQL and wait until it accepts connections
pg_restart() {
  pg_ctlcluster "$PG_VER" main restart
  for _ in $(seq 1 60); do
    runuser -u postgres -- pg_isready -q && return 0
    sleep 1
  done
  echo "ERROR: PostgreSQL did not come back" >&2
  return 1
}

# ==============================================================================
# 1) Packages
# ==============================================================================
note "installing packages"
apt-get update -y
apt-get install -y postgresql postgresql-contrib "postgresql-server-dev-$PG_VER" \
  build-essential git autoconf automake libtool gettext pkg-config zlib1g-dev \
  curl unzip jq

# ==============================================================================
# 2) sas_fdw (and ReadStat, linked in statically)
# ==============================================================================
note "building ReadStat and sas_fdw"
"$REPO/sas_fdw/build_readstat.sh" "$READSTAT_DIR"
make -C "$REPO/sas_fdw" READSTAT_DIR="$READSTAT_DIR"
make -C "$REPO/sas_fdw" READSTAT_DIR="$READSTAT_DIR" install

cc -O2 -o /usr/local/bin/lineitem_to_sas "$SRV/bench/lineitem_to_sas.c" \
  -I"$READSTAT_DIR/include" "$READSTAT_DIR/lib/libreadstat.a" -lz -lm

# ==============================================================================
# 3) pg_duckdb
# ==============================================================================
# No Ubuntu 26.04 package (PGDG has none for resolute); the release tarball
# is statically linked and embeds DuckDB v2.0.1.
# ------------------------------------------------------------------------------
note "installing pg_duckdb $PG_DUCKDB_VERSION"
TARBALL="pg_duckdb-pg$PG_VER-linux-x86_64.tar.gz"
WORK=$(mktemp -d)
curl -fsSL -o "$WORK/$TARBALL" \
  "https://github.com/duckdb/pg_duckdb/releases/download/$PG_DUCKDB_VERSION/$TARBALL"
echo "$PG_DUCKDB_SHA256  $WORK/$TARBALL" | sha256sum -c -
tar -xzf "$WORK/$TARBALL" -C "$WORK"
install -o root -g root -m 0755 "$WORK/pg_duckdb-pg$PG_VER-linux-x86_64/lib/pg_duckdb.so" \
  "$(pg_config --pkglibdir)/"
install -o root -g root -m 0644 "$WORK/pg_duckdb-pg$PG_VER-linux-x86_64/extension/"* \
  "$(pg_config --sharedir)/extension/"
rm -rf "$WORK"

# ==============================================================================
# 4) /data: the sample files (root-owned, world-readable, never written)
# ==============================================================================
note "copying sample data to /data"
install -d -o root -g root -m 0755 /data /data/sas7bdat /data/csv /data/parquet
install -o root -g root -m 0644 "$SRV/data/sas7bdat/"*.sas7bdat /data/sas7bdat/
install -o root -g root -m 0644 "$SRV/data/csv/"*.csv /data/csv/
install -o root -g root -m 0644 "$SRV/data/parquet/"*.parquet /data/parquet/

# ==============================================================================
# 5) PostgreSQL configuration
# ==============================================================================
# localhost only: pgweb runs on this VM and there is no 5432 firewall rule.
# DuckDB inside the server has no HOME, so it needs an extension directory.
# ------------------------------------------------------------------------------
note "configuring PostgreSQL"
install -d -o postgres -g postgres -m 0700 /var/lib/postgresql/duckdb_extensions
cat > "$PG_CONF_DIR/lab.conf" <<'CONF'
listen_addresses = 'localhost'
timezone = 'UTC'
log_timezone = 'UTC'
shared_buffers = '2GB'
work_mem = '64MB'
maintenance_work_mem = '512MB'
shared_preload_libraries = 'pg_duckdb'
duckdb.extension_directory = '/var/lib/postgresql/duckdb_extensions'
duckdb.max_memory = '4GB'
CONF
rm -f "$PG_CONF_DIR/lockdown.conf"     # re-runs: open again for step 6
pg_restart

# ==============================================================================
# 6) Benchmark files: TPC-H lineitem SF1 (6,001,215 rows) in three formats
# ==============================================================================
# Generated here, never committed (the SAS file is ~1 GB). DuckDB's tpch
# extension makes the data; lineitem_to_sas writes the .sas7bdat from a
# '|'-separated copy. Kept across re-runs.
# ------------------------------------------------------------------------------
if [ ! -f /data/bench/lineitem.sas7bdat ]; then
  note "generating benchmark files"
  install -d -o postgres -g postgres -m 0755 /data/bench
  pg -d postgres -c "CREATE EXTENSION IF NOT EXISTS pg_duckdb" \
     -c "SELECT duckdb.raw_query(\$\$SET home_directory = '/var/lib/postgresql'\$\$)" \
     -c "SELECT duckdb.raw_query(\$\$INSTALL tpch; LOAD tpch; CALL dbgen(sf = 1);
           COPY lineitem TO '/data/bench/lineitem.parquet' (FORMAT parquet);
           COPY lineitem TO '/data/bench/lineitem.csv' (FORMAT csv, HEADER);
           COPY lineitem TO '/data/bench/lineitem.psv' (DELIMITER '|', HEADER, QUOTE '')\$\$)" \
     >/dev/null
  pg -d postgres -c "DROP EXTENSION pg_duckdb" >/dev/null
  lineitem_to_sas /data/bench/lineitem.sas7bdat "$BENCH_ROWS" < /data/bench/lineitem.psv
  rm -f /data/bench/lineitem.psv
  chown -R root:root /data/bench
  chmod 0755 /data/bench
  chmod 0644 /data/bench/*
fi

# ==============================================================================
# 7) Lock DuckDB's file access down to /data (superusers included)
# ==============================================================================
cat > "$PG_CONF_DIR/lockdown.conf" <<'CONF'
duckdb.enable_external_access = false
duckdb.allowed_directories = '/data/'
CONF
pg_restart

# ==============================================================================
# 8) Database
# ==============================================================================
note "building database lab"
pg -v postgres_password="$POSTGRES_PASSWORD" -f "$SRV/sql/01-database.sql"
"$SRV/scripts/make_views.sh" dir csv /data/csv
"$SRV/scripts/make_views.sh" dir parquet /data/parquet
"$SRV/scripts/make_views.sh" view bench lineitem_parquet /data/bench/lineitem.parquet
"$SRV/scripts/make_views.sh" view bench lineitem_csv /data/bench/lineitem.csv

if ! pg -d lab -Atc "SELECT to_regclass('bench.lineitem_native')" | grep -q .; then
  note "loading bench.lineitem_native (a real table, for comparison)"
  pg -d lab -c "CREATE TABLE bench.lineitem_native AS SELECT * FROM bench.lineitem_parquet" \
     -c "VACUUM ANALYZE bench.lineitem_native"
fi

# sas_fdw's regression test against this server, as a self-check. It reads
# the samples from the clone and writes its results into sas_fdw/, so
# postgres needs read access to the clone and owns the build directory.
note "running sas_fdw regression test"
chmod -R a+rX "$REPO"
chown -R postgres:postgres "$REPO/sas_fdw"
if (cd "$REPO/sas_fdw" && runuser -u postgres -- make READSTAT_DIR="$READSTAT_DIR" installcheck); then
  echo "sas_fdw regression test: PASSED" > /root/sas_fdw_test.result
else
  echo "sas_fdw regression test: FAILED (see $REPO/sas_fdw/regression.diffs)" \
    > /root/sas_fdw_test.result
fi
cat /root/sas_fdw_test.result

# ==============================================================================
# 9) pgweb (last: validate.sh treats a reachable pgweb as "setup done")
# ==============================================================================
note "installing pgweb $PGWEB_VERSION"
WORK=$(mktemp -d)
curl -fsSL -o "$WORK/pgweb.zip" \
  "https://github.com/sosedoff/pgweb/releases/download/$PGWEB_VERSION/pgweb_linux_amd64.zip"
unzip -o -q "$WORK/pgweb.zip" -d "$WORK"
install -o root -g root -m 0755 "$WORK/pgweb_linux_amd64" /usr/local/bin/pgweb
rm -rf "$WORK"

cat > /etc/systemd/system/pgweb.service <<'UNIT'
[Unit]
Description=pgweb - web UI for PostgreSQL
After=network.target postgresql.service

[Service]
Type=simple
ExecStart=/usr/local/bin/pgweb --listen=80 --bind=0.0.0.0
Restart=on-failure
User=root
WorkingDirectory=/root

[Install]
WantedBy=multi-user.target
UNIT
if [ -d /run/systemd/system ]; then
  systemctl daemon-reload
  systemctl enable --now pgweb
fi

touch /root/bootstrap.done
note "setup complete"
