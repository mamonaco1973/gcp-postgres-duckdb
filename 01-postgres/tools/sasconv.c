/*
 * ============================================================================
 * FILE: sasconv.c
 * ============================================================================
 * Moves tables between DuckDB and SAS files, so every dataset in the lab can
 * exist as .sas7bdat, .xpt, CSV and Parquet with the same rows. DuckDB reads
 * and writes CSV/Parquet but not SAS; ReadStat (linked in) does SAS.
 *
 *   sasconv write FORMAT DATA SCHEMA OUT [FILE_LABEL]
 *       DATA + SCHEMA -> OUT, FORMAT sas7bdat or xpt (transport version 8:
 *       names up to 32 characters). The table name inside the file is OUT's
 *       base name.
 *
 *   sasconv export IN DATA SCHEMA
 *       IN (.sas7bdat or .xpt) -> DATA + SCHEMA, for DuckDB's read_csv.
 *
 * DATA is text with a header line, fields separated by 0x1f (ASCII unit
 * separator), rows by '\n', no quoting: what DuckDB writes with
 *   COPY t TO 'x.txt' (DELIMITER chr(31), HEADER, QUOTE '', ESCAPE '')
 * An empty field is a missing value. A value containing 0x1f or a newline
 * can't be represented and is an error.
 *
 * SCHEMA has one line per column: name TAB type [TAB format [TAB label]],
 * type being a DuckDB type name. DATE, TIMESTAMP and TIME become SAS
 * numbers with a date/time format (DATE9., DATETIME20., TIME8. unless the
 * schema names one), so sas_fdw types them back as date, timestamp and
 * interval. VARCHAR becomes a SAS string as wide as its longest value;
 * every other type a SAS number (a double). Export writes the same form,
 * keeping each variable's format and label.
 *
 * Build: cc -O2 -o sasconv sasconv.c -I<readstat>/include \
 *          <readstat>/lib/libreadstat.a -lz -lm
 * ============================================================================
 */
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "readstat.h"

#define SEP '\x1f'
#define SAS_EPOCH_JDN 2436935L	/* Julian day number of 1960-01-01 */

typedef enum
{
	K_NUMBER, K_STRING, K_DATE, K_DATETIME, K_TIME
} Kind;

typedef struct
{
	char	   *name;
	char	   *type;
	char	   *format;
	char	   *label;
	Kind		kind;
	size_t		width;			/* strings: longest value in bytes */
	readstat_variable_t *var;
} Column;

static const char *progname = "sasconv";

static void
die(const char *fmt,...)
{
	va_list		ap;

	fprintf(stderr, "%s: ", progname);
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
	exit(1);
}

static void *
xmalloc(size_t n)
{
	void	   *p = calloc(1, n ? n : 1);

	if (p == NULL)
		die("out of memory");
	return p;
}

static char *
xstrdup(const char *s)
{
	char	   *p = strdup(s ? s : "");

	if (p == NULL)
		die("out of memory");
	return p;
}

/* Read one line of any length into *buf; returns its length or -1 at EOF. */
static ssize_t
read_line(FILE *f, char **buf, size_t *cap)
{
	ssize_t		n = getline(buf, cap, f);

	if (n > 0 && (*buf)[n - 1] == '\n')
		(*buf)[--n] = '\0';
	return n;
}

/* Split line in place on sep; returns the number of fields (at most max). */
static int
split(char *line, char sep, char **fields, int max)
{
	int			n = 0;
	char	   *start = line;

	for (char *p = line;; p++)
	{
		if (*p == sep || *p == '\0')
		{
			int			end = (*p == '\0');

			*p = '\0';
			if (n < max)
				fields[n] = start;
			n++;
			if (end)
				return n;
			start = p + 1;
		}
	}
}

/* ----------------------------------------------------------------------------
 * Dates: the proleptic Gregorian calendar through Julian day numbers
 * ----------------------------------------------------------------------------
 */
static long
jdn(long y, long m, long d)
{
	long		a = (14 - m) / 12;
	long		yy = y + 4800 - a;
	long		mm = m + 12 * a - 3;

	return d + (153 * mm + 2) / 5 + 365 * yy + yy / 4 - yy / 100 + yy / 400 - 32045;
}

static void
civil(long j, long *y, long *m, long *d)
{
	long		a = j + 32044;
	long		b = (4 * a + 3) / 146097;
	long		c = a - 146097 * b / 4;
	long		dd = (4 * c + 3) / 1461;
	long		e = c - 1461 * dd / 4;
	long		mm = (5 * e + 2) / 153;

	*d = e - (153 * mm + 2) / 5 + 1;
	*m = mm + 3 - 12 * (mm / 10);
	*y = 100 * b + dd - 4800 + mm / 10;
}

/* "HH:MM:SS[.ffffff]" -> seconds; returns 0 on bad input */
static int
parse_clock(const char *s, double *secs)
{
	int			h, mi, n = 0;
	double		sec;

	if (sscanf(s, "%d:%d:%lf%n", &h, &mi, &sec, &n) != 3 || s[n] != '\0')
		return 0;
	*secs = h * 3600.0 + mi * 60.0 + sec;
	return 1;
}

static int
parse_value(Kind kind, const char *s, double *out)
{
	long		y, m, d;
	int			n = 0;
	char	   *end;

	switch (kind)
	{
		case K_DATE:
			if (sscanf(s, "%ld-%ld-%ld%n", &y, &m, &d, &n) != 3 || s[n] != '\0')
				return 0;
			*out = (double) (jdn(y, m, d) - SAS_EPOCH_JDN);
			return 1;
		case K_DATETIME:
			{
				double		secs;

				if (sscanf(s, "%ld-%ld-%ld %n", &y, &m, &d, &n) != 3 ||
					!parse_clock(s + n, &secs))
					return 0;
				*out = (double) (jdn(y, m, d) - SAS_EPOCH_JDN) * 86400.0 + secs;
				return 1;
			}
		case K_TIME:
			return parse_clock(s, out);
		default:
			if (strcmp(s, "true") == 0 || strcmp(s, "false") == 0)
			{
				*out = (s[0] == 't');
				return 1;
			}
			errno = 0;
			*out = strtod(s, &end);
			return errno == 0 && end != s && *end == '\0';
	}
}

/* ----------------------------------------------------------------------------
 * Schema
 * ----------------------------------------------------------------------------
 */
static Kind
kind_of_type(const char *type)
{
	if (strcmp(type, "VARCHAR") == 0 || strcmp(type, "UUID") == 0)
		return K_STRING;
	if (strcmp(type, "DATE") == 0)
		return K_DATE;
	if (strncmp(type, "TIMESTAMP", 9) == 0)
		return K_DATETIME;
	if (strcmp(type, "TIME") == 0)
		return K_TIME;
	return K_NUMBER;
}

static const char *
default_format(Kind kind)
{
	switch (kind)
	{
		case K_DATE:
			return "DATE9.";
		case K_DATETIME:
			return "DATETIME20.";
		case K_TIME:
			return "TIME8.";
		default:
			return "";
	}
}

static Column *
read_schema(const char *path, int *ncols)
{
	FILE	   *f = fopen(path, "r");
	char	   *line = NULL;
	size_t		cap = 0;
	Column	   *cols = NULL;
	int			n = 0;

	if (f == NULL)
		die("%s: %s", path, strerror(errno));
	while (read_line(f, &line, &cap) >= 0)
	{
		char	   *fld[4] = {0};
		int			nf;

		if (line[0] == '\0')
			continue;
		nf = split(line, '\t', fld, 4);
		if (nf < 2)
			die("%s: line %d: expected name<TAB>type", path, n + 1);
		cols = realloc(cols, sizeof(Column) * (n + 1));
		if (cols == NULL)
			die("out of memory");
		memset(&cols[n], 0, sizeof(Column));
		cols[n].name = xstrdup(fld[0]);
		cols[n].type = xstrdup(fld[1]);
		cols[n].kind = kind_of_type(fld[1]);
		cols[n].format = xstrdup(nf > 2 && fld[2][0] ? fld[2]
								 : default_format(cols[n].kind));
		cols[n].label = xstrdup(nf > 3 ? fld[3] : "");
		n++;
	}
	free(line);
	fclose(f);
	if (n == 0)
		die("%s: no columns", path);
	*ncols = n;
	return cols;
}

/* ----------------------------------------------------------------------------
 * write: text -> .sas7bdat / .xpt
 * ----------------------------------------------------------------------------
 */
static ssize_t
write_bytes(const void *buf, size_t len, void *ctx)
{
	const char *p = buf;
	size_t		left = len;

	while (left > 0)
	{
		ssize_t		n = write(*(int *) ctx, p, left);

		if (n < 0)
		{
			if (errno == EINTR)
				continue;
			return -1;
		}
		p += n;
		left -= n;
	}
	return len;
}

static void
check(readstat_error_t e, const char *what)
{
	if (e != READSTAT_OK)
		die("%s: %s", what, readstat_error_message(e));
}

static int
cmd_write(int argc, char **argv)
{
	const char *format, *data, *schema, *out, *label;
	int			ncols, fd;
	Column	   *cols;
	FILE	   *f;
	char	   *line = NULL;
	char	  **fld;
	size_t		cap = 0;
	long		rows = 0, n = 0;
	readstat_writer_t *w;
	char	   *table, *dot;
	int			xpt;

	if (argc < 6 || argc > 7)
		die("usage: sasconv write sas7bdat|xpt DATA SCHEMA OUT [FILE_LABEL]");
	format = argv[2];
	data = argv[3];
	schema = argv[4];
	out = argv[5];
	label = argc > 6 ? argv[6] : NULL;
	if (strcmp(format, "sas7bdat") != 0 && strcmp(format, "xpt") != 0)
		die("format must be sas7bdat or xpt");
	xpt = (format[0] == 'x');

	cols = read_schema(schema, &ncols);
	fld = xmalloc(sizeof(char *) * (ncols + 1));

	/* pass 1: count rows (SAS stores the count first) and string widths */
	if ((f = fopen(data, "r")) == NULL)
		die("%s: %s", data, strerror(errno));
	if (read_line(f, &line, &cap) < 0)
		die("%s: empty file", data);
	if (split(line, SEP, fld, ncols + 1) != ncols)
		die("%s: header has a different number of columns than %s", data, schema);
	for (int i = 0; i < ncols; i++)
		if (strcmp(fld[i], cols[i].name) != 0)
			die("%s: column %d is \"%s\" in the header, \"%s\" in the schema",
				data, i + 1, fld[i], cols[i].name);
	while (read_line(f, &line, &cap) >= 0)
	{
		rows++;
		if (split(line, SEP, fld, ncols + 1) != ncols)
			die("%s: line %ld: expected %d fields (a value with a newline or 0x1f?)",
				data, rows + 1, ncols);
		for (int i = 0; i < ncols; i++)
			if (cols[i].kind == K_STRING && strlen(fld[i]) > cols[i].width)
				cols[i].width = strlen(fld[i]);
	}

	/* pass 2: write */
	if ((fd = open(out, O_WRONLY | O_CREAT | O_TRUNC, 0644)) < 0)
		die("%s: %s", out, strerror(errno));
	table = xstrdup(strrchr(out, '/') ? strrchr(out, '/') + 1 : out);
	if ((dot = strrchr(table, '.')) != NULL)
		*dot = '\0';
	for (char *p = table; *p; p++)
		if (*p >= 'a' && *p <= 'z')
			*p -= 'a' - 'A';

	w = readstat_writer_init();
	readstat_set_data_writer(w, write_bytes);
	check(readstat_writer_set_table_name(w, table), "table name");
	if (label)
		check(readstat_writer_set_file_label(w, label), "file label");
	if (xpt)
		check(readstat_writer_set_file_format_version(w, 8), "xpt version");
	for (int i = 0; i < ncols; i++)
	{
		Column	   *c = &cols[i];

		c->var = readstat_add_variable(w, c->name,
									   c->kind == K_STRING ? READSTAT_TYPE_STRING : READSTAT_TYPE_DOUBLE,
									   c->kind == K_STRING ? (c->width ? c->width : 1) : 0);
		if (c->format[0])
			readstat_variable_set_format(c->var, c->format);
		if (c->label[0])
			readstat_variable_set_label(c->var, c->label);
	}
	if (xpt)
		check(readstat_begin_writing_xport(w, &fd, rows), "begin");
	else
		check(readstat_begin_writing_sas7bdat(w, &fd, rows), "begin");

	rewind(f);
	read_line(f, &line, &cap);	/* header */
	while (read_line(f, &line, &cap) >= 0)
	{
		n++;
		split(line, SEP, fld, ncols + 1);
		check(readstat_begin_row(w), "row");
		for (int i = 0; i < ncols; i++)
		{
			Column	   *c = &cols[i];
			double		d;

			if (c->kind == K_STRING)
				check(readstat_insert_string_value(w, c->var, fld[i]), c->name);
			else if (fld[i][0] == '\0')
				check(readstat_insert_missing_value(w, c->var), c->name);
			else if (parse_value(c->kind, fld[i], &d))
				check(readstat_insert_double_value(w, c->var, d), c->name);
			else
				die("%s: line %ld, column %s: can't read \"%s\" as %s",
					data, n + 1, c->name, fld[i], c->type);
		}
		check(readstat_end_row(w), "row");
	}
	check(readstat_end_writing(w), "end");
	readstat_writer_free(w);
	if (close(fd) != 0)
		die("%s: %s", out, strerror(errno));
	fclose(f);
	fprintf(stderr, "%s: wrote %ld rows to %s\n", progname, n, out);
	return 0;
}

/* ----------------------------------------------------------------------------
 * export: .sas7bdat / .xpt -> text
 * ----------------------------------------------------------------------------
 * The format decides the kind, as in sas_fdw: names compared without width
 * and decimals. Only the common families are listed; anything else stays a
 * number (DuckDB DOUBLE), which loses nothing.
 */
static const char *const date_formats[] = {
	"DATE", "DDMMYY", "E8601DA", "IS8601DA", "MMDDYY", "MONYY", "WEEKDATE",
	"WORDDATE", "YYMMDD", "YYMMDDN", "B8601DA", "EURDFDD", "JULIAN", NULL};
static const char *const datetime_formats[] = {
	"DATETIME", "E8601DT", "IS8601DT", "B8601DT", "DATEAMPM", "E8601DN",
	"IS8601DN", "MDYAMPM", NULL};
static const char *const time_formats[] = {
	"TIME", "HHMM", "TOD", "E8601TM", "IS8601TM", "B8601TM", "TIMEAMPM", NULL};

static int
in_list(const char *name, const char *const *list)
{
	for (; *list; list++)
		if (strcmp(name, *list) == 0)
			return 1;
	return 0;
}

static Kind
kind_of_format(const char *format)
{
	char		name[64];
	size_t		len;

	if (format == NULL || format[0] == '\0' || format[0] == '$' ||
		(len = strlen(format)) >= sizeof(name))
		return K_NUMBER;
	for (size_t i = 0; i <= len; i++)
		name[i] = (format[i] >= 'a' && format[i] <= 'z') ? format[i] - 32 : format[i];
	while (len > 0 && ((name[len - 1] >= '0' && name[len - 1] <= '9') ||
					   name[len - 1] == '.'))
		name[--len] = '\0';
	if (in_list(name, date_formats))
		return K_DATE;
	if (in_list(name, datetime_formats))
		return K_DATETIME;
	if (in_list(name, time_formats))
		return K_TIME;
	return K_NUMBER;
}

typedef struct
{
	FILE	   *out;
	FILE	   *schema;
	int			nvars;
	Kind	   *kinds;
	int			cur;			/* row being written, -1 before the first */
	long		rows;
	const char *path;
} ExportCtx;

static int
exp_metadata(readstat_metadata_t *md, void *ctx)
{
	ExportCtx  *x = ctx;

	x->nvars = readstat_get_var_count(md);
	x->kinds = xmalloc(sizeof(Kind) * (x->nvars > 0 ? x->nvars : 1));
	return READSTAT_HANDLER_OK;
}

static const char *
duck_type(Kind k)
{
	switch (k)
	{
		case K_STRING:
			return "VARCHAR";
		case K_DATE:
			return "DATE";
		case K_DATETIME:
			return "TIMESTAMP";
		case K_TIME:
			return "TIME";
		default:
			return "DOUBLE";
	}
}

/* names, formats and labels can't carry the separators either */
static void
put_clean(FILE *f, const char *s, int is_schema)
{
	for (; s && *s; s++)
	{
		if (*s == '\n' || *s == '\r' || *s == SEP || (is_schema && *s == '\t'))
			die("a name, format or label contains a tab, newline or 0x1f");
		fputc(*s, f);
	}
}

static int
exp_variable(int index, readstat_variable_t *v, const char *val_labels, void *ctx)
{
	ExportCtx  *x = ctx;
	const char *format = readstat_variable_get_format(v);
	const char *label = readstat_variable_get_label(v);
	Kind		k = readstat_variable_get_type_class(v) == READSTAT_TYPE_CLASS_STRING
		? K_STRING : kind_of_format(format);

	x->kinds[index] = k;
	put_clean(x->schema, readstat_variable_get_name(v), 1);
	fprintf(x->schema, "\t%s\t", duck_type(k));
	put_clean(x->schema, format, 1);
	fputc('\t', x->schema);
	put_clean(x->schema, label, 1);
	fputc('\n', x->schema);

	if (index > 0)
		fputc(SEP, x->out);
	put_clean(x->out, readstat_variable_get_name(v), 0);
	if (index == x->nvars - 1)
		fputc('\n', x->out);
	return READSTAT_HANDLER_OK;
}

static void
put_number(FILE *f, double d)
{
	char		buf[40];

	/* shortest form that reads back as the same double */
	for (int prec = 15; prec <= 17; prec++)
	{
		snprintf(buf, sizeof(buf), "%.*g", prec, d);
		if (strtod(buf, NULL) == d)
			break;
	}
	fputs(buf, f);
}

static void
put_clock(FILE *f, double secs, const char *what, const char *path)
{
	double		whole = floor(secs + 1e-7);
	long		s = (long) whole;
	double		frac = secs - whole;

	if (s < 0 || s >= 86400)
		die("%s: %s %.17g seconds is not a time of day", path, what, secs);
	fprintf(f, "%02ld:%02ld:%02ld", s / 3600, s / 60 % 60, s % 60);
	if (frac > 5e-7)
		fprintf(f, ".%06ld", lrint(frac * 1e6) % 1000000);
}

static int
exp_value(int obs, readstat_variable_t *v, readstat_value_t val, void *ctx)
{
	ExportCtx  *x = ctx;
	int			i = readstat_variable_get_index(v);
	Kind		k = x->kinds[i];

	if (obs != x->cur)
	{
		x->cur = obs;
		x->rows++;
	}
	if (i > 0)
		fputc(SEP, x->out);
	if (!readstat_value_is_missing(val, v))
	{
		if (k == K_STRING)
			put_clean(x->out, readstat_string_value(val), 0);
		else
		{
			double		d = readstat_double_value(val);
			long		y, m, dd;

			if (readstat_value_type(val) != READSTAT_TYPE_DOUBLE)
				d = readstat_value_type(val) == READSTAT_TYPE_FLOAT ? readstat_float_value(val)
					: readstat_value_type(val) == READSTAT_TYPE_INT32 ? readstat_int32_value(val)
					: readstat_value_type(val) == READSTAT_TYPE_INT16 ? readstat_int16_value(val)
					: readstat_int8_value(val);
			if (isnan(d))
				;				/* missing */
			else if (k == K_DATE)
			{
				civil((long) floor(d) + SAS_EPOCH_JDN, &y, &m, &dd);
				fprintf(x->out, "%04ld-%02ld-%02ld", y, m, dd);
			}
			else if (k == K_DATETIME)
			{
				double		days = floor(d / 86400.0);

				civil((long) days + SAS_EPOCH_JDN, &y, &m, &dd);
				fprintf(x->out, "%04ld-%02ld-%02ld ", y, m, dd);
				put_clock(x->out, d - days * 86400.0, "datetime", x->path);
			}
			else if (k == K_TIME)
				put_clock(x->out, d, "time", x->path);
			else
				put_number(x->out, d);
		}
	}
	if (i == x->nvars - 1)
		fputc('\n', x->out);
	return READSTAT_HANDLER_OK;
}

static void
exp_error(const char *msg, void *ctx)
{
	fprintf(stderr, "%s: %s", progname, msg);
}

static int
cmd_export(int argc, char **argv)
{
	ExportCtx	x = {0};
	readstat_parser_t *p;
	readstat_error_t e;
	const char *in;
	size_t		len;

	if (argc != 5)
		die("usage: sasconv export IN.sas7bdat|IN.xpt DATA SCHEMA");
	in = argv[2];
	x.path = in;
	x.cur = -1;
	if ((x.out = fopen(argv[3], "w")) == NULL)
		die("%s: %s", argv[3], strerror(errno));
	if ((x.schema = fopen(argv[4], "w")) == NULL)
		die("%s: %s", argv[4], strerror(errno));

	p = readstat_parser_init();
	readstat_set_metadata_handler(p, exp_metadata);
	readstat_set_variable_handler(p, exp_variable);
	readstat_set_value_handler(p, exp_value);
	readstat_set_error_handler(p, exp_error);
	len = strlen(in);
	if (len > 4 && strcasecmp(in + len - 4, ".xpt") == 0)
		e = readstat_parse_xport(p, in, &x);
	else
		e = readstat_parse_sas7bdat(p, in, &x);
	readstat_parser_free(p);
	if (e != READSTAT_OK)
		die("%s: %s", in, readstat_error_message(e));
	if (fclose(x.out) != 0 || fclose(x.schema) != 0)
		die("write failed: %s", strerror(errno));
	fprintf(stderr, "%s: exported %ld rows from %s\n", progname, x.rows, in);
	return 0;
}

int
main(int argc, char **argv)
{
	if (argc >= 2 && strcmp(argv[1], "write") == 0)
		return cmd_write(argc, argv);
	if (argc >= 2 && strcmp(argv[1], "export") == 0)
		return cmd_export(argc, argv);
	fprintf(stderr,
			"usage: sasconv write sas7bdat|xpt DATA SCHEMA OUT [FILE_LABEL]\n"
			"       sasconv export IN.sas7bdat|IN.xpt DATA SCHEMA\n");
	return 2;
}
