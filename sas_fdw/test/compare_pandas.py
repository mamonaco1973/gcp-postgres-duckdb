#!/usr/bin/python3 -I
"""Compare every sas_fdw table with pandas' independent SAS reader.

pandas.read_sas has its own sas7bdat and xport parsers (not ReadStat), so
agreement is evidence the values are right, not just that ReadStat ran.

Usage:  compare_pandas.py [SCHEMA] [DATABASE]   (default sas_foreign, lab)
Each file is found through its foreign server's directory option. Runs
psql as the current user; prints one line per table and a summary.
Exit status 1 if any table disagrees.

Dates, timestamps and times are compared as SAS numbers (days or seconds
since 1960-01-01, seconds since midnight), so the result does not depend on
which formats each side recognizes as dates.
"""

import csv
import io
import math
import subprocess
import sys

import pandas as pd

SAS_EPOCH = pd.Timestamp("1960-01-01")
NULL_MARK = "__sas_fdw_null_7f3a__"


def psql(db, sql):
    """Run sql with psql and return stdout as text."""
    return subprocess.run(["psql", "-X", "-q", "-d", db, "-c", sql],
                          check=True, capture_output=True, text=True).stdout


def pg_tables(db, schema):
    """{table: (path, [(column, sas_name, type)])} for the schema."""
    out = psql(db, f"""COPY (
        SELECT c.relname,
               (SELECT substr(o, 11) FROM unnest(s.srvoptions) o
                 WHERE o LIKE 'directory=%') || '/' ||
               (SELECT substr(o, 10) FROM unnest(ft.ftoptions) o
                 WHERE o LIKE 'filename=%'),
               a.attname,
               coalesce((SELECT substr(o, 10) FROM unnest(a.attfdwoptions) o
                          WHERE o LIKE 'sas_name=%'), a.attname),
               format_type(a.atttypid, a.atttypmod)
        FROM pg_class c
        JOIN pg_namespace n ON n.oid = c.relnamespace
        JOIN pg_foreign_table ft ON ft.ftrelid = c.oid
        JOIN pg_foreign_server s ON s.oid = ft.ftserver
        JOIN pg_attribute a ON a.attrelid = c.oid AND a.attnum > 0
        WHERE n.nspname = '{schema}'
        ORDER BY c.relname, a.attnum) TO STDOUT WITH CSV""")
    tables = {}
    for rel, fname, col, sas_name, typ in csv.reader(io.StringIO(out)):
        tables.setdefault(rel, (fname, []))[1].append((col, sas_name, typ))
    return tables


def pg_rows(db, schema, table, cols):
    """Rows as lists of strings (None for NULL), numbers in SAS units."""
    exprs = []
    for col, _, typ in cols:
        q = '"' + col.replace('"', '""') + '"'
        if typ == "date":
            exprs.append(f"({q} - date '1960-01-01')::text")
        elif typ.startswith("timestamp"):
            exprs.append(f"(extract(epoch FROM {q} - timestamp '1960-01-01'))::text")
        elif typ.startswith("time") or typ == "interval":
            exprs.append(f"(extract(epoch FROM {q}))::text")
        else:
            exprs.append(f"{q}::text")
    t = '"' + table.replace('"', '""') + '"'
    out = psql(db, f"COPY (SELECT {', '.join(exprs)} FROM {schema}.{t}) "
                   f"TO STDOUT WITH (FORMAT csv, NULL '{NULL_MARK}')")
    return [[None if v == NULL_MARK else v for v in rec]
            for rec in csv.reader(io.StringIO(out))]


def pandas_value(v, typ):
    """A pandas cell as a comparable value in SAS units, or None."""
    if v is None or (isinstance(v, float) and math.isnan(v)) or v is pd.NaT:
        return None
    if isinstance(v, pd.Timestamp):
        secs = (v - SAS_EPOCH).total_seconds()
        return secs / 86400.0 if typ == "date" else secs
    if isinstance(v, bytes):
        v = v.decode("utf-8", "replace")
    if isinstance(v, str):
        return None if v == "" else v
    return float(v)


def same(pg, pd_val, typ):
    """Compare one cell."""
    if pg is None or pd_val is None:
        return pg is None and pd_val is None
    if isinstance(pd_val, str):
        return pg == pd_val
    try:
        a = float(pg)
    except ValueError:
        return False
    b = float(pd_val)
    if typ == "date":
        return math.floor(b) == a
    tol = 1e-3 if typ.startswith(("timestamp", "time", "interval")) else 1e-9
    return abs(a - b) <= tol * max(1.0, abs(b))


def main():
    schema = sys.argv[1] if len(sys.argv) > 1 else "sas_foreign"
    db = sys.argv[2] if len(sys.argv) > 2 else "lab"
    bad = 0
    skipped = 0
    tables = pg_tables(db, schema)
    for table, (path, cols) in sorted(tables.items()):
        try:
            if path.lower().endswith(".xpt"):
                df = pd.read_sas(path, format="xport", encoding="utf-8")
            else:
                df = pd.read_sas(path, format="sas7bdat", encoding="infer")
        except Exception as e:  # pandas can't read it: nothing to compare
            print(f"SKIP  {table:32} pandas: {str(e)[:60]}")
            skipped += 1
            continue
        try:
            rows = pg_rows(db, schema, table, cols)
        except subprocess.CalledProcessError as e:
            print(f"FAIL  {table:32} psql: {e.stderr.strip()[:80]}")
            bad += 1
            continue
        names = {c.lower(): c for c in df.columns}
        problems = []
        if len(rows) != len(df):
            problems.append(f"rows {len(rows)} vs pandas {len(df)}")
        else:
            for ci, (col, sas_name, typ) in enumerate(cols):
                pcol = names.get(sas_name.lower())
                if pcol is None:
                    problems.append(f"{col}: not in pandas")
                    continue
                series = df[pcol].tolist()
                diffs = [i for i, (row, pv) in enumerate(zip(rows, series))
                         if not same(row[ci], pandas_value(pv, typ), typ)]
                if diffs:
                    i = diffs[0]
                    problems.append(
                        f"{col} ({typ}): {len(diffs)} cells differ, first "
                        f"row {i + 1}: pg={rows[i][ci]!r} "
                        f"pandas={pandas_value(series[i], typ)!r}")
        status = "ok  " if not problems else "DIFF"
        bad += bool(problems)
        cells = len(rows) * len(cols)
        print(f"{status}  {table:32} {len(rows):>6} rows {cells:>7} cells"
              + ("" if not problems else "  " + "; ".join(problems[:3])))
    print(f"\n{len(tables)} tables: {len(tables) - bad - skipped} match, "
          f"{bad} differ, {skipped} not readable by pandas")
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
