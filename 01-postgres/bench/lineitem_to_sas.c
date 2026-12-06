/*
 * ============================================================================
 * FILE: lineitem_to_sas.c
 * ============================================================================
 * Writes the TPC-H lineitem table as a SAS data file, so the benchmark can
 * compare the same 6M rows as .sas7bdat, Parquet, CSV and a native table.
 * DuckDB generates lineitem but can't write SAS, and the ReadStat command
 * line tool can't write .sas7bdat from CSV, so this uses ReadStat's writer.
 *
 * Input:  lineitem as '|'-separated text with a header line, unquoted
 *         (TPC-H text never contains '|'), on stdin.
 * Output: argv[1], uncompressed .sas7bdat; argv[2] is the row count, which
 *         SAS stores in the header before any row is written.
 *
 * Numbers are SAS doubles; the three dates become SAS dates (days since
 * 1960-01-01) with format DATE9., so sas_fdw types them as date.
 *
 * Build: cc -O2 -o lineitem_to_sas lineitem_to_sas.c \
 *          -I<readstat>/include <readstat>/lib/libreadstat.a -lz -lm
 * ============================================================================
 */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "readstat.h"

#define NCOLS 16

static const char *const names[NCOLS] = {
	"l_orderkey", "l_partkey", "l_suppkey", "l_linenumber", "l_quantity",
	"l_extendedprice", "l_discount", "l_tax", "l_returnflag", "l_linestatus",
	"l_shipdate", "l_commitdate", "l_receiptdate", "l_shipinstruct",
	"l_shipmode", "l_comment"};

/* string width per column (0: numeric), from the TPC-H column sizes */
static const int strwidth[NCOLS] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 0, 0, 0,
									25, 10, 44};

static int
is_date(int col)
{
	return col >= 10 && col <= 12;
}

static ssize_t
write_bytes(const void *buf, size_t len, void *ctx)
{
	return write(*(int *) ctx, buf, len);
}

/* YYYY-MM-DD -> days since 1960-01-01 (via the Julian day number) */
static double
sas_days(const char *s)
{
	int			y, m, d;
	long		a, yy, mm, jdn;

	if (sscanf(s, "%d-%d-%d", &y, &m, &d) != 3)
		return 0;
	a = (14 - m) / 12;
	yy = y + 4800 - a;
	mm = m + 12 * a - 3;
	jdn = d + (153 * mm + 2) / 5 + 365 * yy + yy / 4 - yy / 100 + yy / 400 - 32045;
	return (double) (jdn - 2436935);	/* 2436935 = JDN of 1960-01-01 */
}

static int
fail(const char *what, readstat_error_t e)
{
	fprintf(stderr, "lineitem_to_sas: %s: %s\n", what, readstat_error_message(e));
	return 1;
}

int
main(int argc, char **argv)
{
	readstat_writer_t *w;
	readstat_variable_t *var[NCOLS];
	readstat_error_t e;
	char		line[1024];
	char	   *field[NCOLS];
	long		rows, n = 0;
	int			fd;

	if (argc != 3)
	{
		fprintf(stderr, "usage: lineitem_to_sas OUTPUT.sas7bdat ROWS < lineitem.psv\n");
		return 2;
	}
	rows = atol(argv[2]);
	if ((fd = open(argv[1], O_WRONLY | O_CREAT | O_TRUNC, 0644)) < 0)
	{
		perror(argv[1]);
		return 1;
	}

	w = readstat_writer_init();
	readstat_set_data_writer(w, write_bytes);
	readstat_writer_set_file_label(w, "TPC-H lineitem (sas_fdw benchmark)");
	for (int i = 0; i < NCOLS; i++)
	{
		var[i] = readstat_add_variable(w, names[i],
									   strwidth[i] ? READSTAT_TYPE_STRING : READSTAT_TYPE_DOUBLE,
									   strwidth[i]);
		if (is_date(i))
			readstat_variable_set_format(var[i], "DATE9");
	}
	if ((e = readstat_begin_writing_sas7bdat(w, &fd, rows)) != READSTAT_OK)
		return fail("begin", e);

	if (fgets(line, sizeof(line), stdin) == NULL)	/* header */
		return fail("empty input", READSTAT_ERROR_READ);
	while (n < rows && fgets(line, sizeof(line), stdin))
	{
		char	   *p = line;

		line[strcspn(line, "\n")] = '\0';
		for (int i = 0; i < NCOLS; i++)
		{
			field[i] = p;
			if ((p = strchr(p, '|')) != NULL)
				*p++ = '\0';
			else
				p = "";
		}
		readstat_begin_row(w);
		for (int i = 0; i < NCOLS; i++)
		{
			if (strwidth[i])
				readstat_insert_string_value(w, var[i], field[i]);
			else
				readstat_insert_double_value(w, var[i],
											 is_date(i) ? sas_days(field[i]) : atof(field[i]));
		}
		if ((e = readstat_end_row(w)) != READSTAT_OK)
			return fail("row", e);
		n++;
	}
	if (n != rows)
	{
		fprintf(stderr, "lineitem_to_sas: expected %ld rows, read %ld\n", rows, n);
		return 1;
	}
	if ((e = readstat_end_writing(w)) != READSTAT_OK)
		return fail("end", e);
	readstat_writer_free(w);
	close(fd);
	fprintf(stderr, "lineitem_to_sas: wrote %ld rows to %s\n", n, argv[1]);
	return 0;
}
