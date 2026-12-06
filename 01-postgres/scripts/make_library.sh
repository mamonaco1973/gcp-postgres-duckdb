#!/bin/bash
# ==============================================================================
# FILE: make_library.sh
# ==============================================================================
# Builds the sample library: every dataset in all four formats, so
# sas.orders, xpt.orders, csv.orders and parquet.orders hold the same rows.
#
#   /data/sas7bdat/<table>.sas7bdat   SAS data set
#   /data/xpt/<table>.xpt             SAS transport file
#   /data/csv/<table>.csv             CSV with a header
#   /data/parquet/<table>.parquet     Parquet
#
# Datasets:
#   TPC-H at scale factor 0.1 (8 tables, made by DuckDB's tpch extension)
#   CDISC pilot ADaM data (adsl, adae, advs, adtte): the original .xpt files
#     from phuse-org/phuse-scripts (MIT), pinned and checksum-verified
#   Palmer penguins (CC0), from 01-postgres/data/penguins.csv
#
# DuckDB (pg_duckdb, extension present in database postgres) writes CSV and
# Parquet; sasconv writes .sas7bdat and .xpt and reads the clinical .xpt
# files. Run as root before DuckDB's file access is locked down. Rewrites
# the library's own files; other files in /data are left alone.
# ==============================================================================

set -euo pipefail

SRV=$(cd "$(dirname "$0")/.." && pwd)
TPCH_SF=0.1
TPCH_TABLES=(region nation customer supplier part partsupp orders lineitem)
CDISC_COMMIT=398a6d33ced9359ffb58c46650a6d488811176b1
CDISC_URL="https://raw.githubusercontent.com/phuse-org/phuse-scripts/$CDISC_COMMIT/data/adam/cdisc"
CDISC_TABLES=(adsl adae advs adtte)
FORMATS=(sas7bdat xpt csv parquet)

note() { echo "NOTE: $(date -u +%H:%M:%S) make_library: $*"; }

# duck SQL: run DuckDB statements inside PostgreSQL, as postgres
duck() {
  (cd /tmp && PGOPTIONS='-c client_min_messages=warning' runuser -u postgres -- \
     psql -X -q -At -v ON_ERROR_STOP=1 -d postgres \
     -c "SELECT duckdb.raw_query(\$q\$$1\$q\$)" >/dev/null)
}

WORK=$(mktemp -d /var/tmp/library.XXXXXX)
trap 'rm -rf "$WORK"' EXIT
for d in txt "${FORMATS[@]}"; do install -d -o postgres "$WORK/$d"; done
chown postgres "$WORK"

# export_sql TABLE: DuckDB statements writing TABLE as Parquet, CSV, and
# the 0x1f-separated text + schema that sasconv reads
export_sql() {
  local t="$1" w="$WORK"
  cat <<SQL
COPY $t TO '$w/parquet/$t.parquet' (FORMAT parquet);
COPY $t TO '$w/csv/$t.csv' (FORMAT csv, HEADER);
COPY $t TO '$w/txt/$t.txt' (DELIMITER chr(31), HEADER, QUOTE '', ESCAPE '');
COPY (SELECT column_name, column_type FROM (DESCRIBE $t))
  TO '$w/txt/$t.schema' (DELIMITER chr(9), HEADER false, QUOTE '');
SQL
}

# ------------------------------------------------------------------------------
# CDISC: download the .xpt originals, export them to text + schema
# ------------------------------------------------------------------------------
note "downloading CDISC pilot data ($CDISC_COMMIT)"
for t in "${CDISC_TABLES[@]}"; do
  curl -fsSL -o "$WORK/xpt/$t.xpt" "$CDISC_URL/$t.xpt"
done
(cd "$WORK/xpt" && sha256sum -c --quiet "$SRV/data/cdisc.sha256")
for t in "${CDISC_TABLES[@]}"; do
  sasconv export "$WORK/xpt/$t.xpt" "$WORK/txt/$t.txt" "$WORK/txt/$t.schema"
  # keep the export's schema (formats, labels) for the .sas7bdat
  mv "$WORK/txt/$t.schema" "$WORK/txt/$t.sasschema"
done
chown -R postgres "$WORK"

# ------------------------------------------------------------------------------
# DuckDB: TPC-H, penguins, and the clinical tables -> CSV, Parquet, text
# ------------------------------------------------------------------------------
note "generating TPC-H (sf $TPCH_SF), penguins, CDISC in DuckDB"
install -o postgres -m 0644 "$SRV/data/penguins.csv" "$WORK/penguins.src.csv"
SQL="SET home_directory = '/var/lib/postgresql'; INSTALL tpch; LOAD tpch;
CALL dbgen(sf = $TPCH_SF);
CREATE TABLE penguins AS
  FROM read_csv('$WORK/penguins.src.csv', nullstr = ['NA', '']);"
for t in "${CDISC_TABLES[@]}"; do
  cols=$(awk -F'\t' '{ printf "%s'\''%s'\'': '\''%s'\''", (NR > 1 ? ", " : ""), $1, $2 }' \
           "$WORK/txt/$t.sasschema")
  SQL+="
CREATE TABLE $t AS FROM read_csv('$WORK/txt/$t.txt', delim = chr(31),
  header = true, quote = '', escape = '', columns = {$cols});
COPY $t TO '$WORK/parquet/$t.parquet' (FORMAT parquet);
COPY $t TO '$WORK/csv/$t.csv' (FORMAT csv, HEADER);"
done
for t in "${TPCH_TABLES[@]}" penguins; do
  SQL+=$'\n'"$(export_sql "$t")"
done
duck "$SQL"

# ------------------------------------------------------------------------------
# SAS files
# ------------------------------------------------------------------------------
note "writing .sas7bdat and .xpt"
for t in "${TPCH_TABLES[@]}"; do
  for f in sas7bdat xpt; do
    sasconv write "$f" "$WORK/txt/$t.txt" "$WORK/txt/$t.schema" \
      "$WORK/$f/$t.$f" "TPC-H $t (scale factor $TPCH_SF)"
  done
done
for f in sas7bdat xpt; do
  sasconv write "$f" "$WORK/txt/penguins.txt" "$WORK/txt/penguins.schema" \
    "$WORK/$f/penguins.$f" "Palmer penguins"
done
for t in "${CDISC_TABLES[@]}"; do     # the .xpt is the original
  sasconv write sas7bdat "$WORK/txt/$t.txt" "$WORK/txt/$t.sasschema" \
    "$WORK/sas7bdat/$t.sas7bdat" "CDISC pilot ADaM $t"
done

# ------------------------------------------------------------------------------
# Install (root-owned, world-readable)
# ------------------------------------------------------------------------------
for f in "${FORMATS[@]}"; do
  install -d -o root -g root -m 0755 "/data/$f"
  install -o root -g root -m 0644 "$WORK/$f/"* "/data/$f/"
done
note "library: $(ls /data/sas7bdat | wc -l) tables x ${#FORMATS[@]} formats"
