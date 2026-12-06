#!/bin/bash
# ==============================================================================
# FILE: make_views.sh
# ==============================================================================
# Creates one typed view per CSV or Parquet file, read by pg_duckdb on every
# query, so x.csv appears as a table x with real column types:
#
#   make_views.sh dir  SCHEMA DIRECTORY        every *.csv / *.parquet in it
#   make_views.sh view SCHEMA NAME FILE        one file, explicit view name
#
# Why a script and not a SQL function: pg_duckdb refuses DuckDB execution
# inside PL/pgSQL, and a statement that touches duckdb.query() runs entirely
# in DuckDB (whose format() differs from PostgreSQL's). So the columns come
# from DuckDB's DESCRIBE and the view is built here.
#
# pg_duckdb's read_csv() / read_parquet() return one duckdb.row column; each
# view casts r['col'] to a PostgreSQL type so pgweb and joins see columns.
# CSV: "NA" and empty fields are NULL (the penguins data uses NA).
# Idempotent: CREATE OR REPLACE VIEW. Runs psql as postgres on database lab.
# ==============================================================================

set -euo pipefail

DB=${DB:-lab}
PSQL=(runuser -u postgres -- psql -X -d "$DB" -At -v ON_ERROR_STOP=1)

# DuckDB type -> PostgreSQL type; anything unmapped (lists, structs) as text.
pgtype() {
  case "$1" in
    VARCHAR) echo text ;;
    BIGINT|HUGEINT|UBIGINT|UINTEGER) echo bigint ;;
    INTEGER|USMALLINT) echo integer ;;
    SMALLINT|TINYINT|UTINYINT) echo smallint ;;
    DOUBLE) echo 'double precision' ;;
    FLOAT) echo real ;;
    BOOLEAN) echo boolean ;;
    DATE) echo date ;;
    "TIMESTAMP WITH TIME ZONE") echo timestamptz ;;
    TIMESTAMP*) echo timestamp ;;
    TIME) echo time ;;
    INTERVAL) echo interval ;;
    BLOB) echo bytea ;;
    UUID) echo uuid ;;
    DECIMAL*) echo "numeric${1#DECIMAL}" ;;
    *) echo text ;;
  esac
}

reader_for() {
  case "$1" in
    *.csv) echo "read_csv('$1', nullstr = ['NA', ''])" ;;
    *.parquet) echo "read_parquet('$1')" ;;
    *) return 1 ;;
  esac
}

# make_view SCHEMA NAME FILE
make_view() {
  local schema="$1" name="$2" file="$3" src desc cols="" c t qc
  src=$(reader_for "$file")
  if ! desc=$("${PSQL[@]}" -F $'\t' -c "SELECT r['column_name']::text, r['column_type']::text FROM duckdb.query(\$q\$DESCRIBE FROM $src\$q\$) r" 2>&1); then
    echo "make_views: SKIP $schema.$name: $(echo "$desc" | grep -m1 ERROR | cut -c1-120)" >&2
    return 0
  fi
  while IFS=$'\t' read -r c t; do
    [ -z "$c" ] && continue
    qc=$(printf '%s' "$c" | tr 'A-Z' 'a-z' | sed 's/"/""/g')
    cols+="${cols:+, }(r['${c//\'/\'\'}'])::$(pgtype "$t") AS \"$qc\""
  done <<< "$desc"
  "${PSQL[@]}" -c "CREATE OR REPLACE VIEW \"$schema\".\"$name\" AS SELECT $cols FROM duckdb.query(\$q\$FROM $src\$q\$) r" >/dev/null
  echo "make_views: $schema.$name <- $file"
}

case "${1:-}" in
  dir)
    schema="$2" dir="$3"
    for f in "$dir"/*.csv "$dir"/*.parquet; do
      [ -f "$f" ] || continue
      name=$(basename "${f%.*}" | tr 'A-Z' 'a-z' | sed 's/[^a-z0-9_]/_/g')
      make_view "$schema" "$name" "$f"
    done ;;
  view)
    make_view "$2" "$3" "$4" ;;
  *)
    echo "usage: make_views.sh dir SCHEMA DIR | view SCHEMA NAME FILE" >&2
    exit 2 ;;
esac
