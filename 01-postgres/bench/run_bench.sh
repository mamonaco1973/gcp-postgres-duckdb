#!/bin/bash
# ==============================================================================
# FILE: run_bench.sh   (on the VM: sudo bash run_bench.sh [RUNS])
# ==============================================================================
# Times four queries against the same 6,001,215-row TPC-H lineitem table in
# four forms, and prints the median of RUNS runs (default 3) in ms:
#
#   bench.lineitem_sas      view over sas_fdw foreign table sas_foreign.bench_lineitem
#   bench.lineitem_parquet  pg_duckdb view over lineitem.parquet
#   bench.lineitem_csv      pg_duckdb view over lineitem.csv
#   bench.lineitem_native   a real PostgreSQL table (no index)
#
#   count      SELECT count(*)
#   aggregate  TPC-H Q1-style GROUP BY over a date filter
#   lookup     one order's rows (no index anywhere: every form scans)
#   limit      SELECT * ... LIMIT 100 (what pgweb's table view runs)
# ==============================================================================

set -euo pipefail

RUNS=${1:-3}
TABLES=(bench.lineitem_sas bench.lineitem_parquet bench.lineitem_csv bench.lineitem_native)
declare -A Q=(
  [1_count]="SELECT count(*) FROM %s"
  [2_aggregate]="SELECT l_returnflag, l_linestatus, sum(l_quantity), avg(l_extendedprice), count(*) FROM %s WHERE l_shipdate <= date '1998-09-02' GROUP BY 1, 2 ORDER BY 1, 2"
  [3_lookup]="SELECT * FROM %s WHERE l_orderkey = 4242"
  [4_limit]="SELECT * FROM %s LIMIT 100"
)

# time_ms SQL: one run's elapsed time in ms, from psql's \timing
time_ms() {
  (cd /tmp && runuser -u postgres -- psql -X -d lab -At -v ON_ERROR_STOP=1 \
     -c '\timing on' -c "$1") | grep -o 'Time: [0-9.]*' | cut -d' ' -f2
}

median() { sort -n | awk '{ a[NR] = $1 } END { printf "%.0f", a[int((NR + 1) / 2)] }'; }

printf '%-12s' query; for t in "${TABLES[@]}"; do printf '%14s' "${t#bench.lineitem_}"; done; echo
for q in $(printf '%s\n' "${!Q[@]}" | sort); do
  printf '%-12s' "${q#*_}"
  for t in "${TABLES[@]}"; do
    sql=$(printf "${Q[$q]}" "$t")
    printf '%14s' "$(for _ in $(seq "$RUNS"); do time_ms "$sql"; done | median)"
  done
  echo
done
