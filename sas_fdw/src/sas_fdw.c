/*-------------------------------------------------------------------------
 *
 * sas_fdw.c
 *		Foreign-data wrapper for SAS data files (.sas7bdat) and SAS transport
 *		files (.xpt, versions 5 and 8), built on the ReadStat library.
 *
 *	  CREATE SERVER s FOREIGN DATA WRAPPER sas_fdw
 *		  OPTIONS (directory '/data/sas7bdat');
 *	  IMPORT FOREIGN SCHEMA any_name FROM SERVER s INTO sas;
 *
 * creates one foreign table per *.sas7bdat and *.xpt file in the directory,
 * named
 * after the file (lowercased), with column types taken from each SAS
 * variable's format: DATE-family formats become date, DATETIME-family
 * timestamp, TIME-family interval (SAS uses TIME formats for durations past
 * 24 hours as well as times of day), other numbers double precision,
 * character variables text.
 *
 * Design notes
 *
 * - ReadStat pushes values through callbacks; PostgreSQL pulls rows.  A scan
 *	 parses the file in batches that grow 4x (1024 rows, then 4096, ...)
 *	 into a tuplestore (spills to disk past work_mem) and returns rows from
 *	 it, parsing the next batch only when the previous one is used up.  So
 *	 LIMIT 100 parses about 1024 rows, not the whole file.  Each batch
 *	 restarts ReadStat with a row offset, and ReadStat reads and skips every
 *	 row before it (cheaply: no value callbacks); with 4x growth the rows
 *	 skipped add up to about a third of the file.  Fixed-size batches would
 *	 make that quadratic.
 * - A scan that needs no column (count(*)) never parses rows: the live row
 *	 count in the file header (deleted rows excluded) is the answer.
 * - Only the columns a query uses are converted: the rest are skipped inside
 *	 ReadStat (READSTAT_HANDLER_SKIP_VARIABLE).
 * - Callbacks never ereport.  An error found in a callback is recorded and
 *	 the callback returns READSTAT_HANDLER_ABORT; the error is raised after
 *	 ReadStat has returned and cleaned up.  Query cancel is polled the same
 *	 way (once per page and once per row).  Anything that can still longjmp
 *	 out (out of memory) is caught to free the parser and close the file;
 *	 ReadStat's own parse context leaks in that rare case.
 * - Files are opened with OpenTransientFile, so PostgreSQL closes them at
 *	 transaction abort whatever happens.
 * - The planner gets the exact row count from the file header.
 * - Transport files (.xpt) have no row count in the header (version 5) or
 *	 one ReadStat doesn't report, so for them count(*) parses the rows (one
 *	 variable only) and the planner estimates the count from the file size
 *	 and the row width.  A transport file can hold several data sets;
 *	 ReadStat reads only the first, so IMPORT skips such files.
 * - Setting the directory or filename options requires superuser or
 *	 pg_read_server_files, as for file_fdw.  Reading a table needs only
 *	 SELECT on it.
 *
 *-------------------------------------------------------------------------
 */
#include "postgres.h"

#include <ctype.h>
#include <fcntl.h>
#include <float.h>
#include <math.h>
#include <sys/stat.h>
#include <unistd.h>

#include "access/htup_details.h"
#include "access/reloptions.h"
#include "access/sysattr.h"
#include "access/table.h"
#include "catalog/pg_attribute.h"
#include "catalog/pg_authid.h"
#include "catalog/pg_foreign_server.h"
#include "catalog/pg_foreign_table.h"
#include "catalog/pg_type.h"
#include "commands/defrem.h"
#include "commands/explain.h"
#include "commands/explain_format.h"
#include "commands/explain_state.h"
#include "executor/executor.h"
#include "foreign/fdwapi.h"
#include "foreign/foreign.h"
#include "mb/pg_wchar.h"
#include "miscadmin.h"
#include "nodes/makefuncs.h"
#include "nodes/miscnodes.h"
#include "optimizer/cost.h"
#include "optimizer/optimizer.h"
#include "optimizer/pathnode.h"
#include "optimizer/planmain.h"
#include "optimizer/restrictinfo.h"
#include "parser/scansup.h"
#include "storage/fd.h"
#include "utils/acl.h"
#include "utils/builtins.h"
#include "utils/date.h"
#include "utils/datetime.h"
#include "utils/float.h"
#include "utils/lsyscache.h"
#include "utils/memutils.h"
#include "utils/rel.h"
#include "utils/sampling.h"
#include "utils/timestamp.h"
#include "utils/tuplestore.h"

#include "readstat.h"

PG_MODULE_MAGIC_EXT(
					.name = "sas_fdw",
					.version = "1.0"
);

/* Days and seconds from the SAS epoch (1960-01-01) to PostgreSQL's (2000). */
#define SAS_TO_PG_DAYS		14610
#define SAS_TO_PG_SECONDS	(14610.0 * 86400.0)

/* File kinds, by file name suffix (case-insensitive) */
typedef enum SasFileKind
{
	SAS_FILE_NONE,
	SAS_FILE_SAS7BDAT,
	SAS_FILE_XPORT
} SasFileKind;

static SasFileKind
sas_file_kind(const char *name, size_t *stemlen)
{
	size_t		len = strlen(name);

	if (len > 9 && pg_strcasecmp(name + len - 9, ".sas7bdat") == 0)
	{
		if (stemlen)
			*stemlen = len - 9;
		return SAS_FILE_SAS7BDAT;
	}
	if (len > 4 && pg_strcasecmp(name + len - 4, ".xpt") == 0)
	{
		if (stemlen)
			*stemlen = len - 4;
		return SAS_FILE_XPORT;
	}
	return SAS_FILE_NONE;
}

/* var_to_col marker: variable kept only so rows are counted (count(*)) */
#define SAS_COUNT_ONLY		(-2)

/* ----------------------------------------------------------------------
 * Options
 * ----------------------------------------------------------------------
 */
typedef struct SasFdwOption
{
	const char *optname;
	Oid			optcontext;
} SasFdwOption;

static const SasFdwOption valid_options[] = {
	{"directory", ForeignServerRelationId},
	{"blank_as_null", ForeignServerRelationId},
	{"encoding", ForeignServerRelationId},
	{"filename", ForeignTableRelationId},
	{"blank_as_null", ForeignTableRelationId},
	{"encoding", ForeignTableRelationId},
	{"sas_name", AttributeRelationId},
	{"sas_format", AttributeRelationId},
	{"sas_label", AttributeRelationId},
	{NULL, InvalidOid}
};

/* What a foreign table's options resolve to */
typedef struct SasTableOptions
{
	char	   *path;			/* directory/filename */
	char	   *filename;		/* for messages: no machine-specific path */
	bool		blank_as_null;	/* empty strings become NULL (default) */
	char	   *encoding;		/* iconv name overriding the file's, or NULL */
} SasTableOptions;

/* ----------------------------------------------------------------------
 * SAS formats -> value kinds
 * ----------------------------------------------------------------------
 * A SAS number is a date, datetime or time only by virtue of its display
 * format.  Format names are compared without their width and decimals:
 * "DATE9.", "DATE." and "DATE" are all DATE; "E8601DA10." is E8601DA.
 */
typedef enum SasKind
{
	SAS_KIND_NUMBER,
	SAS_KIND_STRING,
	SAS_KIND_DATE,				/* days since 1960-01-01 */
	SAS_KIND_DATETIME,			/* seconds since 1960-01-01 00:00:00 */
	SAS_KIND_TIME				/* seconds since midnight */
} SasKind;

static const char *const sas_date_formats[] = {
	"B8601DA", "DATE", "DAY", "DDMMYY", "DDMMYYB", "DDMMYYC", "DDMMYYD",
	"DDMMYYN", "DDMMYYP", "DDMMYYS", "DOWNAME", "E8601DA", "EURDFDD",
	"EURDFDE", "EURDFDN", "EURDFMY", "EURDFWDX", "EURDFWKX", "IS8601DA",
	"JULDAY", "JULIAN", "MINGUO", "MMDDYY", "MMDDYYB", "MMDDYYC", "MMDDYYD",
	"MMDDYYN", "MMDDYYP", "MMDDYYS", "MMYY", "MMYYC", "MMYYD", "MMYYN",
	"MMYYP", "MMYYS", "MONNAME", "MONTH", "MONYY", "ND8601DA", "NENGO",
	"NLDATE", "NLDATEL", "NLDATEM", "NLDATEMN", "NLDATES", "NLDATEW",
	"NLDATEWN", "NLDATEYM", "NLDATEYQ", "NLDATEYR", "NLDATEYW", "PDJULG",
	"PDJULI", "QTR", "QTRR", "WEEKDATE", "WEEKDATX", "WEEKDAY", "WEEKU",
	"WEEKV", "WEEKW", "WORDDATE", "WORDDATX", "YEAR", "YYMM", "YYMMC",
	"YYMMD", "YYMMDD", "YYMMDDB", "YYMMDDC", "YYMMDDD", "YYMMDDN", "YYMMDDP",
	"YYMMDDS", "YYMMN", "YYMMP", "YYMMS", "YYMON", "YYQ", "YYQC", "YYQD",
	"YYQN", "YYQP", "YYQR", "YYQRC", "YYQRD", "YYQRN", "YYQRP", "YYQRS",
	"YYQS", NULL
};

static const char *const sas_datetime_formats[] = {
	"B8601DN", "B8601DT", "B8601DZ", "B8601LX", "DATEAMPM", "DATETIME",
	"DTDATE", "DTMONYY", "DTWKDATX", "DTYEAR", "DTYYQC", "E8601DN",
	"E8601DT", "E8601DZ", "E8601LX", "IS8601DN", "IS8601DT", "IS8601DZ",
	"MDYAMPM", "ND8601DN", "ND8601DT", "ND8601DZ", "NLDATM", "NLDATMAP",
	"NLDATMDT", "NLDATML", "NLDATMM", "NLDATMMD", "NLDATMMDL", "NLDATMMDM",
	"NLDATMMDN", "NLDATMMDS", "NLDATMMDW", "NLDATMS", "NLDATMW", "NLDATMWN",
	"NLDATMYM", "NLDATMYQ", "NLDATMYR", "NLDATMYW", NULL
};

static const char *const sas_time_formats[] = {
	"B8601LZ", "B8601TM", "B8601TZ", "E8601LZ", "E8601TM", "E8601TZ",
	"HHMM", "HOUR", "IS8601LZ", "IS8601TM", "IS8601TZ", "MMSS", "ND8601TM",
	"ND8601TZ", "NLTIMAP", "NLTIME", "TIME", "TIMEAMPM", "TOD", NULL
};

static bool
in_list(const char *name, const char *const *list)
{
	for (; *list; list++)
		if (strcmp(name, *list) == 0)
			return true;
	return false;
}

static SasKind
sas_kind(bool is_string, const char *format)
{
	char		name[64];
	size_t		len;

	if (is_string)
		return SAS_KIND_STRING;
	if (format == NULL || format[0] == '\0' || format[0] == '$')
		return SAS_KIND_NUMBER;
	len = strlen(format);
	if (len >= sizeof(name))
		return SAS_KIND_NUMBER;
	for (size_t i = 0; i < len; i++)
		name[i] = pg_ascii_toupper((unsigned char) format[i]);
	name[len] = '\0';
	/* strip the width and decimals: DATE9. -> DATE, TIME20.3 -> TIME */
	while (len > 0 && (isdigit((unsigned char) name[len - 1]) ||
					   name[len - 1] == '.'))
		name[--len] = '\0';

	if (in_list(name, sas_date_formats))
		return SAS_KIND_DATE;
	if (in_list(name, sas_datetime_formats))
		return SAS_KIND_DATETIME;
	if (in_list(name, sas_time_formats))
		return SAS_KIND_TIME;
	return SAS_KIND_NUMBER;
}

static const char *
sas_kind_pgtype(SasKind kind)
{
	switch (kind)
	{
		case SAS_KIND_STRING:
			return "text";
		case SAS_KIND_DATE:
			return "date";
		case SAS_KIND_DATETIME:
			return "timestamp";
		case SAS_KIND_TIME:
			return "interval";	/* durations can exceed 24:00 */
		default:
			return "double precision";
	}
}

/* ----------------------------------------------------------------------
 * ReadStat plumbing shared by metadata reads, scans and ANALYZE
 * ----------------------------------------------------------------------
 * Every callback context starts with SasCommon, so the error handler can
 * fill it whatever the caller.
 */
typedef struct SasCommon
{
	char		rs_error[256];	/* last message from ReadStat */
	char	   *errmsg;			/* our own error, recorded in a callback */
	int			errcode;
} SasCommon;

/*
 * File I/O for ReadStat.  Transport files are read through a buffer: their
 * reader asks for one row per read, which would otherwise be a system call
 * per row.  SAS data sets are read unbuffered: ReadStat reads whole pages
 * there, and copying them through a buffer measured slower.
 */
#define SAS_IO_BUFSIZE	(64 * 1024)

typedef struct SasIo
{
	int			fd;
	char	   *buf;			/* NULL: unbuffered */
	size_t		len;			/* valid bytes in buf */
	size_t		pos;			/* next byte to hand out */
	off_t		bufstart;		/* file offset of buf[0] */
} SasIo;

static int
sas_io_open(const char *path, void *io_ctx)
{
	SasIo	   *io = (SasIo *) io_ctx;

	io->fd = OpenTransientFile(path, O_RDONLY | PG_BINARY);
	io->len = io->pos = 0;
	io->bufstart = 0;
	return io->fd;
}

static int
sas_io_close(void *io_ctx)
{
	SasIo	   *io = (SasIo *) io_ctx;
	int			rc = 0;

	if (io->fd >= 0)
		rc = CloseTransientFile(io->fd);
	io->fd = -1;
	return rc;
}

static readstat_off_t
sas_io_seek(readstat_off_t offset, readstat_io_flags_t whence, void *io_ctx)
{
	SasIo	   *io = (SasIo *) io_ctx;
	off_t		target;
	off_t		r;

	if (io->buf == NULL)
		return lseek(io->fd, offset, (whence == READSTAT_SEEK_SET) ? SEEK_SET :
					 (whence == READSTAT_SEEK_CUR) ? SEEK_CUR : SEEK_END);
	if (whence == READSTAT_SEEK_END)
		r = lseek(io->fd, offset, SEEK_END);
	else
	{
		target = (whence == READSTAT_SEEK_SET) ? offset
			: io->bufstart + (off_t) io->pos + offset;
		/* inside the buffer: no system call */
		if (target >= io->bufstart && target <= io->bufstart + (off_t) io->len)
		{
			io->pos = target - io->bufstart;
			return target;
		}
		r = lseek(io->fd, target, SEEK_SET);
	}
	if (r < 0)
		return -1;
	io->bufstart = r;
	io->len = io->pos = 0;
	return r;
}

static ssize_t
sas_io_fill(int fd, char *dst, size_t n)
{
	ssize_t		r;

	do
		r = read(fd, dst, n);
	while (r < 0 && errno == EINTR);
	return r;
}

static ssize_t
sas_io_read(void *buf, size_t nbyte, void *io_ctx)
{
	SasIo	   *io = (SasIo *) io_ctx;
	char	   *dst = buf;
	size_t		done = 0;

	if (io->buf == NULL)
		return sas_io_fill(io->fd, buf, nbyte);
	while (done < nbyte)
	{
		ssize_t		r;

		if (io->pos < io->len)
		{
			size_t		n = Min(io->len - io->pos, nbyte - done);

			memcpy(dst + done, io->buf + io->pos, n);
			io->pos += n;
			done += n;
			continue;
		}
		/* buffer used up: the file position is now at its end */
		io->bufstart += io->len;
		io->len = io->pos = 0;
		if (nbyte - done >= SAS_IO_BUFSIZE)
		{
			/* big read (a SAS page): straight into the caller's buffer */
			r = sas_io_fill(io->fd, dst + done, nbyte - done);
			if (r > 0)
			{
				io->bufstart += r;
				done += r;
				continue;
			}
		}
		else
		{
			r = sas_io_fill(io->fd, io->buf, SAS_IO_BUFSIZE);
			if (r > 0)
			{
				io->len = r;
				continue;
			}
		}
		if (r < 0)
			return done > 0 ? (ssize_t) done : -1;
		break;					/* end of file */
	}
	return done;
}

/* Called once per page: the place to notice a query cancel. */
static readstat_error_t
sas_io_update(long file_size, readstat_progress_handler progress_handler,
			  void *user_ctx, void *io_ctx)
{
	if (QueryCancelPending || ProcDiePending)
		return READSTAT_ERROR_USER_ABORT;
	return READSTAT_OK;
}

static void
sas_rs_error(const char *message, void *ctx)
{
	SasCommon  *c = (SasCommon *) ctx;
	size_t		len;

	strlcpy(c->rs_error, message, sizeof(c->rs_error));
	len = strlen(c->rs_error);
	while (len > 0 && (c->rs_error[len - 1] == '\n' ||
					   c->rs_error[len - 1] == ' '))
		c->rs_error[--len] = '\0';
}

/*
 * Run the parser on path with our I/O and error handlers.  The parser is
 * always freed and the file always closed, even if a PostgreSQL error is
 * thrown from inside a callback.
 */
static readstat_error_t
sas_parse(readstat_parser_t *parser, const char *path, SasCommon *common,
		  const char *encoding)
{
	volatile SasIo io = {-1, NULL, 0, 0, 0};
	volatile readstat_error_t rc = READSTAT_OK;

	readstat_set_open_handler(parser, sas_io_open);
	readstat_set_close_handler(parser, sas_io_close);
	readstat_set_seek_handler(parser, sas_io_seek);
	readstat_set_read_handler(parser, sas_io_read);
	readstat_set_update_handler(parser, sas_io_update);
	/*
	 * The buffer is malloc'd, not palloc'd: callers run the parse in a
	 * context that is reset after every row.  PG_FINALLY frees it.
	 */
	if (sas_file_kind(path, NULL) == SAS_FILE_XPORT &&
		(io.buf = malloc(SAS_IO_BUFSIZE)) == NULL)
	{
		readstat_parser_free(parser);
		ereport(ERROR,
				(errcode(ERRCODE_OUT_OF_MEMORY),
				 errmsg("out of memory")));
	}
	readstat_set_io_ctx(parser, (void *) &io);
	readstat_set_error_handler(parser, sas_rs_error);
	if (encoding)
		readstat_set_file_character_encoding(parser, encoding);

	PG_TRY();
	{
		if (sas_file_kind(path, NULL) == SAS_FILE_XPORT)
			rc = readstat_parse_xport(parser, path, common);
		else
			rc = readstat_parse_sas7bdat(parser, path, common);
	}
	PG_FINALLY();
	{
		if (io.fd >= 0)
			CloseTransientFile(io.fd);
		readstat_parser_free(parser);
		free(io.buf);
	}
	PG_END_TRY();

	return rc;
}

static readstat_parser_t *
sas_parser_new(void)
{
	readstat_parser_t *parser = readstat_parser_init();

	if (parser == NULL)
		ereport(ERROR,
				(errcode(ERRCODE_OUT_OF_MEMORY),
				 errmsg("out of memory initializing the SAS reader")));
	return parser;
}

static void
sas_require_utf8(void)
{
	if (GetDatabaseEncoding() != PG_UTF8)
		ereport(ERROR,
				(errcode(ERRCODE_FEATURE_NOT_SUPPORTED),
				 errmsg("sas_fdw requires a UTF8 database")));
}

/* ----------------------------------------------------------------------
 * Metadata: row count and, optionally, the variables
 * ----------------------------------------------------------------------
 */
typedef struct SasVarInfo
{
	char	   *name;
	char	   *format;
	char	   *label;
	SasKind		kind;
} SasVarInfo;

typedef struct SasMeta
{
	SasCommon	c;
	bool		want_vars;
	bool		done;			/* we aborted on purpose: everything read */
	int64		row_count;		/* -1: not in the header (.xpt) */
	int			var_count;
	int64		row_width;		/* bytes per row (want_vars only) */
	List	   *vars;			/* SasVarInfo * */
} SasMeta;

static int
meta_metadata_cb(readstat_metadata_t *metadata, void *ctx)
{
	SasMeta    *m = (SasMeta *) ctx;

	m->row_count = readstat_get_row_count(metadata);
	m->var_count = readstat_get_var_count(metadata);
	if (!m->want_vars || m->var_count <= 0)
	{
		m->done = true;
		return READSTAT_HANDLER_ABORT;
	}
	return READSTAT_HANDLER_OK;
}

static char *
utf8_or_null(const char *s)
{
	if (s == NULL || s[0] == '\0' ||
		!pg_verify_mbstr(PG_UTF8, s, strlen(s), true))
		return NULL;
	return pstrdup(s);
}

static int
meta_variable_cb(int index, readstat_variable_t *variable,
				 const char *val_labels, void *ctx)
{
	SasMeta    *m = (SasMeta *) ctx;
	SasVarInfo *v = palloc0(sizeof(SasVarInfo));
	const char *name = readstat_variable_get_name(variable);

	if (!pg_verify_mbstr(PG_UTF8, name, strlen(name), true))
	{
		m->c.errmsg = psprintf("variable %d has a name that is not valid UTF-8",
							   index + 1);
		return READSTAT_HANDLER_ABORT;
	}
	v->name = pstrdup(name);
	v->format = utf8_or_null(readstat_variable_get_format(variable));
	v->label = utf8_or_null(readstat_variable_get_label(variable));
	v->kind = sas_kind(readstat_variable_get_type_class(variable) ==
					   READSTAT_TYPE_CLASS_STRING, v->format);
	m->vars = lappend(m->vars, v);
	m->row_width += readstat_variable_get_storage_width(variable);

	if (index == m->var_count - 1)
	{
		m->done = true;
		return READSTAT_HANDLER_ABORT;
	}
	return READSTAT_HANDLER_OK;
}

/*
 * Read the header (and the variables if want_vars).  Returns false with
 * *err set if the file can't be read; PostgreSQL errors still propagate.
 */
static bool
sas_read_meta(const char *path, const char *encoding, bool want_vars,
			  SasMeta *meta, char **err)
{
	readstat_parser_t *parser = sas_parser_new();
	readstat_error_t rc;

	memset(meta, 0, sizeof(SasMeta));
	meta->want_vars = want_vars;
	meta->row_count = -1;
	readstat_set_metadata_handler(parser, meta_metadata_cb);
	readstat_set_variable_handler(parser, meta_variable_cb);

	rc = sas_parse(parser, path, &meta->c, encoding);

	if (meta->c.errmsg)
	{
		*err = meta->c.errmsg;
		return false;
	}
	if (meta->done || rc == READSTAT_OK)
		return true;
	if (rc == READSTAT_ERROR_OPEN)
		*err = psprintf("could not open file: %m");
	else if (meta->c.rs_error[0])
		*err = pstrdup(meta->c.rs_error);	/* more specific than rc's */
	else
		*err = pstrdup(readstat_error_message(rc));
	return false;
}

/* ----------------------------------------------------------------------
 * Option handling
 * ----------------------------------------------------------------------
 */
static bool
is_valid_option(const char *option, Oid context)
{
	for (const SasFdwOption *opt = valid_options; opt->optname; opt++)
		if (context == opt->optcontext && strcmp(opt->optname, option) == 0)
			return true;
	return false;
}

static void
check_file_privilege(void)
{
	if (!superuser() && !has_privs_of_role(GetUserId(), ROLE_PG_READ_SERVER_FILES))
		ereport(ERROR,
				(errcode(ERRCODE_INSUFFICIENT_PRIVILEGE),
				 errmsg("permission denied to set the directory or filename of a sas_fdw object"),
				 errdetail("Only roles with privileges of the \"%s\" role may set them.",
						   "pg_read_server_files")));
}

PG_FUNCTION_INFO_V1(sas_fdw_validator);

Datum
sas_fdw_validator(PG_FUNCTION_ARGS)
{
	List	   *options_list = untransformRelOptions(PG_GETARG_DATUM(0));
	Oid			catalog = PG_GETARG_OID(1);
	bool		have_directory = false;
	bool		have_filename = false;
	ListCell   *cell;

	foreach(cell, options_list)
	{
		DefElem    *def = (DefElem *) lfirst(cell);

		if (!is_valid_option(def->defname, catalog))
		{
			StringInfoData buf;

			initStringInfo(&buf);
			for (const SasFdwOption *opt = valid_options; opt->optname; opt++)
				if (catalog == opt->optcontext)
					appendStringInfo(&buf, "%s%s", (buf.len > 0) ? ", " : "",
									 opt->optname);
			ereport(ERROR,
					(errcode(ERRCODE_FDW_INVALID_OPTION_NAME),
					 errmsg("invalid option \"%s\"", def->defname),
					 buf.len > 0
					 ? errhint("Valid options in this context are: %s", buf.data)
					 : errhint("There are no valid options in this context.")));
		}

		if (strcmp(def->defname, "directory") == 0)
		{
			char	   *dir = defGetString(def);

			check_file_privilege();
			if (!is_absolute_path(dir))
				ereport(ERROR,
						(errcode(ERRCODE_INVALID_PARAMETER_VALUE),
						 errmsg("directory must be an absolute path")));
			have_directory = true;
		}
		else if (strcmp(def->defname, "filename") == 0)
		{
			char	   *name = defGetString(def);

			check_file_privilege();
			if (name[0] == '\0' || strchr(name, '/') != NULL ||
				strcmp(name, ".") == 0 || strcmp(name, "..") == 0)
				ereport(ERROR,
						(errcode(ERRCODE_INVALID_PARAMETER_VALUE),
						 errmsg("filename must be a file name inside the server's directory, without \"/\"")));
			have_filename = true;
		}
		else if (strcmp(def->defname, "blank_as_null") == 0)
			(void) defGetBoolean(def);
		else if (strcmp(def->defname, "encoding") == 0)
		{
			if (defGetString(def)[0] == '\0')
				ereport(ERROR,
						(errcode(ERRCODE_INVALID_PARAMETER_VALUE),
						 errmsg("encoding must not be empty")));
		}
	}

	if (catalog == ForeignServerRelationId && !have_directory)
		ereport(ERROR,
				(errcode(ERRCODE_FDW_OPTION_NAME_NOT_FOUND),
				 errmsg("a sas_fdw server requires the \"directory\" option")));
	if (catalog == ForeignTableRelationId && !have_filename)
		ereport(ERROR,
				(errcode(ERRCODE_FDW_OPTION_NAME_NOT_FOUND),
				 errmsg("a sas_fdw foreign table requires the \"filename\" option")));

	PG_RETURN_VOID();
}

static char *
server_directory(ForeignServer *server)
{
	ListCell   *lc;

	foreach(lc, server->options)
	{
		DefElem    *def = (DefElem *) lfirst(lc);

		if (strcmp(def->defname, "directory") == 0)
		{
			char	   *dir = pstrdup(defGetString(def));
			size_t		len = strlen(dir);

			while (len > 1 && dir[len - 1] == '/')
				dir[--len] = '\0';
			return dir;
		}
	}
	ereport(ERROR,
			(errcode(ERRCODE_FDW_OPTION_NAME_NOT_FOUND),
			 errmsg("server \"%s\" has no \"directory\" option",
					server->servername)));
	return NULL;				/* keep compiler quiet */
}

static void
get_table_options(Oid relid, SasTableOptions *opts)
{
	ForeignTable *table = GetForeignTable(relid);
	ForeignServer *server = GetForeignServer(table->serverid);
	char	   *filename = NULL;
	ListCell   *lc;

	opts->blank_as_null = true;
	opts->encoding = NULL;

	/* server first, so table options override */
	foreach(lc, server->options)
	{
		DefElem    *def = (DefElem *) lfirst(lc);

		if (strcmp(def->defname, "blank_as_null") == 0)
			opts->blank_as_null = defGetBoolean(def);
		else if (strcmp(def->defname, "encoding") == 0)
			opts->encoding = defGetString(def);
	}
	foreach(lc, table->options)
	{
		DefElem    *def = (DefElem *) lfirst(lc);

		if (strcmp(def->defname, "filename") == 0)
			filename = defGetString(def);
		else if (strcmp(def->defname, "blank_as_null") == 0)
			opts->blank_as_null = defGetBoolean(def);
		else if (strcmp(def->defname, "encoding") == 0)
			opts->encoding = defGetString(def);
	}

	/* the validator ensures this; recheck so a bad catalog can't escape */
	if (filename == NULL || strchr(filename, '/') != NULL)
		ereport(ERROR,
				(errcode(ERRCODE_FDW_OPTION_NAME_NOT_FOUND),
				 errmsg("foreign table \"%s\" has no valid \"filename\" option",
						get_rel_name(relid))));

	opts->filename = filename;
	opts->path = psprintf("%s/%s", server_directory(server), filename);
}

/* ----------------------------------------------------------------------
 * Planning
 * ----------------------------------------------------------------------
 */
typedef struct SasPlanState
{
	SasTableOptions opts;
	BlockNumber pages;
	double		ntuples;
} SasPlanState;

static void
sasGetForeignRelSize(PlannerInfo *root, RelOptInfo *baserel,
					 Oid foreigntableid)
{
	SasPlanState *ps = palloc0(sizeof(SasPlanState));
	struct stat st;
	SasMeta		meta;
	char	   *err;

	get_table_options(foreigntableid, &ps->opts);

	/* A missing or bad file is an error at execution, not at planning. */
	if (stat(ps->opts.path, &st) < 0)
		st.st_size = 10 * BLCKSZ;
	ps->pages = Max(1, (st.st_size + (BLCKSZ - 1)) / BLCKSZ);

	if (sas_read_meta(ps->opts.path, ps->opts.encoding, false, &meta, &err) &&
		meta.row_count >= 0)
		ps->ntuples = (double) meta.row_count;	/* exact, from the header */
	else if (sas_file_kind(ps->opts.path, NULL) == SAS_FILE_XPORT &&
			 sas_read_meta(ps->opts.path, ps->opts.encoding, true, &meta, &err) &&
			 meta.row_width > 0)
	{
		/* rows follow 80-byte header records, ~2 per variable */
		double		data = (double) st.st_size - 80.0 * (8 + 2 * meta.var_count);

		ps->ntuples = clamp_row_est(Max(data, 0) / (double) meta.row_width);
	}
	else
		ps->ntuples = clamp_row_est((double) st.st_size / 100.0);

	baserel->tuples = ps->ntuples;
	baserel->rows = clamp_row_est(ps->ntuples *
								  clauselist_selectivity(root,
														 baserel->baserestrictinfo,
														 0, JOIN_INNER, NULL));
	baserel->fdw_private = ps;
}

/*
 * The attribute numbers a query needs: output columns and those used by
 * restriction clauses.  A whole-row reference needs them all.
 */
static List *
needed_attnums(RelOptInfo *baserel, Oid foreigntableid)
{
	Bitmapset  *attrs = NULL;
	List	   *result = NIL;
	ListCell   *lc;
	int			idx = -1;
	bool		wholerow = false;
	Relation	rel;
	int			natts;

	pull_varattnos((Node *) baserel->reltarget->exprs, baserel->relid, &attrs);
	foreach(lc, baserel->baserestrictinfo)
	{
		RestrictInfo *rinfo = lfirst_node(RestrictInfo, lc);

		pull_varattnos((Node *) rinfo->clause, baserel->relid, &attrs);
	}

	rel = table_open(foreigntableid, AccessShareLock);
	natts = RelationGetDescr(rel)->natts;
	table_close(rel, AccessShareLock);

	while ((idx = bms_next_member(attrs, idx)) >= 0)
	{
		AttrNumber	attnum = idx + FirstLowInvalidHeapAttributeNumber;

		if (attnum == 0)
		{
			wholerow = true;
			break;
		}
		if (attnum > 0)
			result = lappend_int(result, attnum);
	}

	if (wholerow)
	{
		list_free(result);
		result = NIL;
		for (int i = 1; i <= natts; i++)
			result = lappend_int(result, i);
	}
	return result;
}

static void
sasGetForeignPaths(PlannerInfo *root, RelOptInfo *baserel,
				   Oid foreigntableid)
{
	SasPlanState *ps = (SasPlanState *) baserel->fdw_private;
	Cost		run_cost;
	Cost		startup_cost;
	Cost		total_cost;

	/*
	 * Like file_fdw: I/O as for a heap file of the same size, CPU at 10x a
	 * seqscan's per tuple.  The whole file is read before the first row is
	 * returned, so nearly everything is startup cost.
	 */
	run_cost = seq_page_cost * ps->pages +
		(cpu_tuple_cost * 10 + baserel->baserestrictcost.per_tuple) * ps->ntuples;
	startup_cost = baserel->baserestrictcost.startup + run_cost;
	total_cost = startup_cost + cpu_tuple_cost * baserel->rows;

	add_path(baserel, (Path *)
			 create_foreignscan_path(root, baserel,
									 NULL,
									 baserel->rows,
									 0,
									 startup_cost,
									 total_cost,
									 NIL,
									 baserel->lateral_relids,
									 NULL,
									 NIL,
									 needed_attnums(baserel, foreigntableid)));
}

static ForeignScan *
sasGetForeignPlan(PlannerInfo *root, RelOptInfo *baserel,
				  Oid foreigntableid, ForeignPath *best_path,
				  List *tlist, List *scan_clauses, Plan *outer_plan)
{
	scan_clauses = extract_actual_clauses(scan_clauses, false);

	return make_foreignscan(tlist,
							scan_clauses,
							baserel->relid,
							NIL,
							best_path->fdw_private,	/* needed attnums */
							NIL,
							NIL,
							outer_plan);
}

/* ----------------------------------------------------------------------
 * Reading rows
 * ----------------------------------------------------------------------
 */
typedef struct SasColumn
{
	char	   *attname;
	char	   *sas_name;		/* variable to read: sas_name option or name */
	Oid			typid;
	int32		typmod;
	FmgrInfo	infunc;			/* input function, for string conversions */
	Oid			ioparam;
	bool		needed;
	bool		matched;		/* found in the file */
	int			next_same;		/* next needed column reading the same
								 * variable, or -1 */
	SasKind		kind;			/* from the variable's format */
} SasColumn;

typedef struct SasReader
{
	SasCommon	c;

	/* set up by the caller */
	SasTableOptions opts;
	Relation	rel;
	TupleDesc	tupdesc;
	int			natts;
	SasColumn  *cols;
	bool		any_needed;
	MemoryContext scancxt;		/* lives as long as the reader */
	MemoryContext rowcxt;		/* reset after every row */

	/* sink: a tuplestore (scan), a reservoir sample (ANALYZE), or nothing
	 * (count_sink: rows are only counted) */
	Tuplestorestate *ts;
	bool		count_sink;
	bool		analyze;
	HeapTuple  *sample;
	int			targrows;
	int			numrows;
	double		rowstoskip;
	ReservoirStateData rstate;
	MemoryContext samplecxt;

	/* parse state (reset for every batch) */
	int64		row_base;		/* file row number of this batch's first row */
	int64		batch_rows;		/* rows emitted by this batch */
	int		   *var_to_col;		/* ReadStat variable index -> column */
	int			nvars;
	bool		count_var_set;
	bool		checked;		/* needed columns verified present */
	int			cur_obs;
	bool		row_open;
	Datum	   *values;
	bool	   *nulls;
	int64		rows;
} SasReader;

static void
reader_error(SasReader *r, int errcode, const char *fmt,...)
	pg_attribute_printf(3, 4);

static void
reader_error(SasReader *r, int errcode, const char *fmt,...)
{
	MemoryContext old = MemoryContextSwitchTo(r->scancxt);
	StringInfoData buf;

	initStringInfo(&buf);
	for (;;)
	{
		va_list		args;
		int			needed;

		va_start(args, fmt);
		needed = appendStringInfoVA(&buf, fmt, args);
		va_end(args);
		if (needed == 0)
			break;
		enlargeStringInfo(&buf, needed);
	}
	r->c.errmsg = buf.data;
	r->c.errcode = errcode;
	MemoryContextSwitchTo(old);
}

/* Prepare a reader over rel; needed = attnums to read (NIL: count only). */
static SasReader *
reader_new(Relation rel, List *needed)
{
	SasReader  *r = palloc0(sizeof(SasReader));
	ListCell   *lc;

	sas_require_utf8();
	r->rel = rel;
	r->tupdesc = RelationGetDescr(rel);
	r->natts = r->tupdesc->natts;
	get_table_options(RelationGetRelid(rel), &r->opts);
	r->scancxt = CurrentMemoryContext;
	r->rowcxt = AllocSetContextCreate(CurrentMemoryContext, "sas_fdw row",
									  ALLOCSET_DEFAULT_SIZES);
	r->cols = palloc0(sizeof(SasColumn) * Max(r->natts, 1));
	r->values = palloc0(sizeof(Datum) * Max(r->natts, 1));
	r->nulls = palloc(sizeof(bool) * Max(r->natts, 1));

	for (int i = 0; i < r->natts; i++)
	{
		Form_pg_attribute attr = TupleDescAttr(r->tupdesc, i);
		SasColumn  *col = &r->cols[i];
		Oid			infunc;

		if (attr->attisdropped)
			continue;
		col->attname = pstrdup(NameStr(attr->attname));
		col->next_same = -1;
		col->sas_name = col->attname;
		col->typid = attr->atttypid;
		col->typmod = attr->atttypmod;
		getTypeInputInfo(attr->atttypid, &infunc, &col->ioparam);
		fmgr_info(infunc, &col->infunc);

		foreach(lc, GetForeignColumnOptions(RelationGetRelid(rel), i + 1))
		{
			DefElem    *def = (DefElem *) lfirst(lc);

			if (strcmp(def->defname, "sas_name") == 0)
				col->sas_name = defGetString(def);
		}
	}

	foreach(lc, needed)
	{
		int			attnum = lfirst_int(lc);

		if (attnum >= 1 && attnum <= r->natts &&
			!TupleDescAttr(r->tupdesc, attnum - 1)->attisdropped)
		{
			r->cols[attnum - 1].needed = true;
			r->any_needed = true;
		}
	}
	r->cur_obs = -1;
	return r;
}

static int
reader_metadata_cb(readstat_metadata_t *metadata, void *ctx)
{
	SasReader  *r = (SasReader *) ctx;
	MemoryContext old = MemoryContextSwitchTo(r->scancxt);

	if (r->var_to_col == NULL ||
		r->nvars != Max(readstat_get_var_count(metadata), 0))
	{
		r->nvars = Max(readstat_get_var_count(metadata), 0);
		r->var_to_col = palloc(sizeof(int) * Max(r->nvars, 1));
	}
	for (int i = 0; i < r->nvars; i++)
		r->var_to_col[i] = -1;
	MemoryContextSwitchTo(old);
	return READSTAT_HANDLER_OK;
}

static int
reader_variable_cb(int index, readstat_variable_t *variable,
				   const char *val_labels, void *ctx)
{
	SasReader  *r = (SasReader *) ctx;
	const char *name = readstat_variable_get_name(variable);
	SasKind		kind;
	int			last = -1;

	if (index < 0 || index >= r->nvars)
		return READSTAT_HANDLER_SKIP_VARIABLE;
	kind = sas_kind(readstat_variable_get_type_class(variable) ==
					READSTAT_TYPE_CLASS_STRING,
					readstat_variable_get_format(variable));

	/* every column reading this variable; needed ones form a chain */
	for (int i = 0; i < r->natts; i++)
	{
		SasColumn  *col = &r->cols[i];

		if (col->attname == NULL || col->matched ||
			pg_strcasecmp(col->sas_name, name) != 0)
			continue;
		col->matched = true;
		col->kind = kind;
		if (!col->needed)
			continue;
		if (last < 0)
			r->var_to_col[index] = i;
		else
			r->cols[last].next_same = i;
		last = i;
	}
	if (last >= 0)
		return READSTAT_HANDLER_OK;

	/* count(*): keep one variable so every row still reaches us */
	if (!r->any_needed && !r->count_var_set)
	{
		r->count_var_set = true;
		r->var_to_col[index] = SAS_COUNT_ONLY;
		return READSTAT_HANDLER_OK;
	}
	return READSTAT_HANDLER_SKIP_VARIABLE;
}

/* Every needed column must exist in the file. */
static bool
reader_check_columns(SasReader *r)
{
	r->checked = true;
	for (int i = 0; i < r->natts; i++)
	{
		SasColumn  *col = &r->cols[i];

		if (col->needed && !col->matched)
		{
			reader_error(r, ERRCODE_FDW_COLUMN_NAME_NOT_FOUND,
						 "column \"%s\" of foreign table \"%s\" has no SAS variable \"%s\" in file \"%s\"",
						 col->attname, RelationGetRelationName(r->rel),
						 col->sas_name, r->opts.filename);
			return false;
		}
	}
	return true;
}

/* Hand the finished row to the sink. */
static void
reader_emit(SasReader *r)
{
	if (r->count_sink)
		;						/* counted below */
	else if (!r->analyze)
		tuplestore_putvalues(r->ts, r->tupdesc, r->values, r->nulls);
	else
	{
		MemoryContext old = MemoryContextSwitchTo(r->samplecxt);

		/* reservoir sampling, as in file_fdw */
		if (r->numrows < r->targrows)
			r->sample[r->numrows++] = heap_form_tuple(r->tupdesc, r->values,
													  r->nulls);
		else
		{
			if (r->rowstoskip < 0)
				r->rowstoskip = reservoir_get_next_S(&r->rstate, r->rows,
													 r->targrows);
			if (r->rowstoskip <= 0)
			{
				int			k = (int) (r->targrows *
									   sampler_random_fract(&r->rstate.randstate));

				Assert(k >= 0 && k < r->targrows);
				heap_freetuple(r->sample[k]);
				r->sample[k] = heap_form_tuple(r->tupdesc, r->values, r->nulls);
			}
			r->rowstoskip -= 1;
		}
		MemoryContextSwitchTo(old);
	}
	r->rows++;
	r->batch_rows++;
	MemoryContextReset(r->rowcxt);
}

/* Soft-error input-function call: the string form into any type. */
static bool
reader_input(SasReader *r, SasColumn *col, const char *str, Datum *result)
{
	ErrorSaveContext escontext = {T_ErrorSaveContext};

	escontext.details_wanted = true;
	if (InputFunctionCallSafe(&col->infunc, (char *) str, col->ioparam,
							  col->typmod, (Node *) &escontext, result))
		return true;
	reader_error(r, escontext.error_data ? escontext.error_data->sqlerrcode
				 : ERRCODE_INVALID_TEXT_REPRESENTATION,
				 "column \"%s\", row " INT64_FORMAT ": %s", col->attname, r->row_base + r->cur_obs + 1,
				 escontext.error_data ? escontext.error_data->message
				 : "invalid input");
	return false;
}

static bool
out_of_range(SasReader *r, SasColumn *col, double d, const char *type)
{
	reader_error(r, ERRCODE_DATETIME_VALUE_OUT_OF_RANGE,
				 "column \"%s\", row " INT64_FORMAT ": SAS value %s is out of range for type %s",
				 col->attname, r->row_base + r->cur_obs + 1, float8out_internal(d), type);
	return false;
}

/*
 * SAS datetime seconds -> PostgreSQL microseconds.  Whole seconds and the
 * fraction are converted separately: multiplying a ~1e11 double by 1e6 would
 * add rounding noise of its own on top of the value's.
 */
static bool
sas_seconds_to_pg_us(double secs, Timestamp *out)
{
	double		whole;
	double		frac;
	int64		us;

	if (!isfinite(secs))
		return false;
	whole = floor(secs);
	frac = secs - whole;
	whole -= SAS_TO_PG_SECONDS;
	if (whole < -9.2e12 || whole > 9.2e12)
		return false;
	us = (int64) whole * USECS_PER_SEC + (int64) rint(frac * 1e6);
	if (!IS_VALID_TIMESTAMP(us))
		return false;
	*out = us;
	return true;
}

/* A SAS number in the column's natural type, as text (for other types). */
static char *
number_as_text(SasColumn *col, double d)
{
	switch (col->kind)
	{
		case SAS_KIND_DATE:
			{
				double		days = floor(d) - SAS_TO_PG_DAYS;

				if (isfinite(days) && days > -1e9 && days < 1e9 &&
					IS_VALID_DATE((DateADT) days))
					return DatumGetCString(DirectFunctionCall1(date_out,
															   DateADTGetDatum((DateADT) days)));
				break;
			}
		case SAS_KIND_DATETIME:
			{
				Timestamp	ts;

				if (sas_seconds_to_pg_us(d, &ts))
					return DatumGetCString(DirectFunctionCall1(timestamp_out,
															   TimestampGetDatum(ts)));
				break;
			}
		case SAS_KIND_TIME:
			if (d >= 0 && d <= 86400)
				return DatumGetCString(DirectFunctionCall1(time_out,
														   TimeADTGetDatum((TimeADT) rint(d * 1e6))));
			break;
		default:
			break;
	}
	return float8out_internal(d);
}

static bool
convert_number(SasReader *r, SasColumn *col, double d, Datum *out)
{
	switch (col->typid)
	{
		case FLOAT8OID:
			*out = Float8GetDatum(d);
			return true;

		case FLOAT4OID:
			if (isfinite(d) && fabs(d) > FLT_MAX)
				return out_of_range(r, col, d, "real");
			*out = Float4GetDatum((float4) d);
			return true;

		case INT2OID:
		case INT4OID:
		case INT8OID:
			{
				double		lo = (col->typid == INT2OID) ? PG_INT16_MIN :
					(col->typid == INT4OID) ? PG_INT32_MIN : (double) PG_INT64_MIN;
				double		hi = (col->typid == INT2OID) ? PG_INT16_MAX :
					(col->typid == INT4OID) ? PG_INT32_MAX : 9223372036854774784.0;

				if (!isfinite(d) || d != rint(d) || d < lo || d > hi)
				{
					reader_error(r, ERRCODE_NUMERIC_VALUE_OUT_OF_RANGE,
								 "column \"%s\", row " INT64_FORMAT ": SAS value %s is not a valid %s",
								 col->attname, r->row_base + r->cur_obs + 1,
								 float8out_internal(d),
								 format_type_be(col->typid));
					return false;
				}
				*out = (col->typid == INT2OID) ? Int16GetDatum((int16) d) :
					(col->typid == INT4OID) ? Int32GetDatum((int32) d) :
					Int64GetDatum((int64) d);
				return true;
			}

		case DATEOID:
			{
				double		days = (col->kind == SAS_KIND_DATETIME)
					? floor(d / 86400.0) : floor(d);

				days -= SAS_TO_PG_DAYS;
				if (!isfinite(days) || days <= -1e9 || days >= 1e9 ||
					!IS_VALID_DATE((DateADT) days))
					return out_of_range(r, col, d, "date");
				*out = DateADTGetDatum((DateADT) days);
				return true;
			}

		case TIMESTAMPOID:
		case TIMESTAMPTZOID:
			{
				/* SAS datetimes have no time zone; timestamptz reads UTC */
				double		secs = (col->kind == SAS_KIND_DATE) ? d * 86400.0 : d;
				Timestamp	ts;

				if (!sas_seconds_to_pg_us(secs, &ts))
					return out_of_range(r, col, d, format_type_be(col->typid));
				*out = TimestampGetDatum(ts);
				return true;
			}

		case TIMEOID:
			{
				double		secs = d;

				if (col->kind == SAS_KIND_DATETIME)
				{
					secs = fmod(d, 86400.0);
					if (secs < 0)
						secs += 86400.0;
				}
				if (!isfinite(secs) || secs < 0 || secs > 86400.0)
				{
					reader_error(r, ERRCODE_DATETIME_VALUE_OUT_OF_RANGE,
								 "column \"%s\", row " INT64_FORMAT ": SAS time %s seconds is outside 00:00-24:00; declare the column as interval to read durations",
								 col->attname, r->row_base + r->cur_obs + 1,
								 float8out_internal(d));
					return false;
				}
				*out = TimeADTGetDatum((TimeADT) rint(secs * 1e6));
				return true;
			}

		case INTERVALOID:
			{
				double		us = rint(d * 1e6);
				Interval   *iv;

				if (!isfinite(us) || fabs(us) >= 9.2e18)
					return out_of_range(r, col, d, "interval");
				iv = palloc0(sizeof(Interval));
				iv->time = (TimeOffset) us;
				*out = IntervalPGetDatum(iv);
				return true;
			}

		default:
			return reader_input(r, col, number_as_text(col, d), out);
	}
}

static bool
convert_value(SasReader *r, SasColumn *col, int ci,
			  readstat_variable_t *variable, readstat_value_t value)
{
	readstat_type_t type = readstat_value_type(value);

	if (readstat_value_is_missing(value, variable))
		return true;			/* stays NULL: . and .A-.Z alike */

	if (type == READSTAT_TYPE_STRING || type == READSTAT_TYPE_STRING_REF)
	{
		const char *s = readstat_string_value(value);
		size_t		len;

		if (s == NULL)
			return true;
		len = strlen(s);		/* ReadStat already trimmed the padding */
		if (len == 0 && r->opts.blank_as_null)
			return true;
		if (!pg_verify_mbstr(PG_UTF8, s, len, true))
		{
			reader_error(r, ERRCODE_CHARACTER_NOT_IN_REPERTOIRE,
						 "column \"%s\", row " INT64_FORMAT ": value is not valid UTF-8 (set the \"encoding\" option?)",
						 col->attname, r->row_base + r->cur_obs + 1);
			return false;
		}
		if (col->typid == TEXTOID)
			r->values[ci] = PointerGetDatum(cstring_to_text_with_len(s, len));
		else if (!reader_input(r, col, s, &r->values[ci]))
			return false;
	}
	else
	{
		double		d;

		switch (type)
		{
			case READSTAT_TYPE_INT8:
				d = readstat_int8_value(value);
				break;
			case READSTAT_TYPE_INT16:
				d = readstat_int16_value(value);
				break;
			case READSTAT_TYPE_INT32:
				d = readstat_int32_value(value);
				break;
			case READSTAT_TYPE_FLOAT:
				d = readstat_float_value(value);
				break;
			default:
				d = readstat_double_value(value);
				break;
		}
		if (isnan(d))
			return true;
		if (!convert_number(r, col, d, &r->values[ci]))
			return false;
	}
	r->nulls[ci] = false;
	return true;
}

static int
reader_value_cb(int obs_index, readstat_variable_t *variable,
				readstat_value_t value, void *ctx)
{
	SasReader  *r = (SasReader *) ctx;
	int			vi = readstat_variable_get_index(variable);
	int			ci;

	if (obs_index != r->cur_obs)
	{
		if (!r->checked && !reader_check_columns(r))
			return READSTAT_HANDLER_ABORT;
		if (r->row_open)
			reader_emit(r);
		if (QueryCancelPending || ProcDiePending)
			return READSTAT_HANDLER_ABORT;
		for (int i = 0; i < r->natts; i++)
			r->nulls[i] = true;
		r->cur_obs = obs_index;
		r->row_open = true;
	}

	if (vi < 0 || vi >= r->nvars)
		return READSTAT_HANDLER_OK;
	for (ci = r->var_to_col[vi]; ci >= 0; ci = r->cols[ci].next_same)
		if (!convert_value(r, &r->cols[ci], ci, variable, value))
			return READSTAT_HANDLER_ABORT;
	return READSTAT_HANDLER_OK;	/* also SAS_COUNT_ONLY (< 0) */
}

/*
 * Parse rows [offset, offset + limit) of the file (limit 0: to the end) into
 * the reader's sink.  Errors are raised here, after ReadStat has returned.
 */
static void
reader_run(SasReader *r, int64 offset, int64 limit)
{
	readstat_parser_t *parser = sas_parser_new();
	MemoryContext old;
	readstat_error_t rc;

	/* per-batch state: variables are matched again on every parse */
	r->row_base = offset;
	r->batch_rows = 0;
	r->count_var_set = false;
	r->checked = false;
	r->cur_obs = -1;
	r->row_open = false;
	for (int i = 0; i < r->natts; i++)
	{
		r->cols[i].matched = false;
		r->cols[i].next_same = -1;
	}

	readstat_set_metadata_handler(parser, reader_metadata_cb);
	readstat_set_variable_handler(parser, reader_variable_cb);
	readstat_set_value_handler(parser, reader_value_cb);
	if (offset > 0)
		readstat_set_row_offset(parser, (long) offset);
	if (limit > 0)
		readstat_set_row_limit(parser, (long) limit);

	old = MemoryContextSwitchTo(r->rowcxt);
	rc = sas_parse(parser, r->opts.path, &r->c, r->opts.encoding);
	MemoryContextSwitchTo(old);

	if (r->c.errmsg)
		ereport(ERROR,
				(errcode(r->c.errcode ? r->c.errcode : ERRCODE_DATA_EXCEPTION),
				 errmsg("%s", r->c.errmsg)));
	if (QueryCancelPending || ProcDiePending)
		CHECK_FOR_INTERRUPTS();
	if (rc == READSTAT_ERROR_OPEN)
		ereport(ERROR,
				(errcode_for_file_access(),
				 errmsg("could not open SAS file \"%s\": %m", r->opts.path)));
	if (rc != READSTAT_OK)
		ereport(ERROR,
				(errcode(ERRCODE_DATA_CORRUPTED),
				 errmsg("could not read SAS file \"%s\": %s", r->opts.path,
						readstat_error_message(rc)),
				 r->c.rs_error[0] ? errdetail("%s", r->c.rs_error) : 0));

	if (!r->checked && !reader_check_columns(r))
		ereport(ERROR,
				(errcode(r->c.errcode), errmsg("%s", r->c.errmsg)));
	if (r->row_open)
	{
		old = MemoryContextSwitchTo(r->rowcxt);
		reader_emit(r);
		MemoryContextSwitchTo(old);
		r->row_open = false;
	}
}

/* ----------------------------------------------------------------------
 * Executor callbacks
 * ----------------------------------------------------------------------
 */
/* First batch, growth factor and cap (ReadStat's row limit is 32-bit) */
#define SAS_FIRST_BATCH		1024
#define SAS_BATCH_GROWTH	4
#define SAS_MAX_BATCH		(INT64CONST(1) << 30)

typedef struct SasScanState
{
	SasReader  *reader;
	TupleTableSlot *mslot;		/* minimal-tuple slot for the tuplestore */
	int64		read;			/* tuples returned since the last rescan */
	int64		next_offset;	/* first file row not yet parsed */
	int64		next_batch;		/* size of the next batch */
	bool		eof;			/* whole file parsed */

	/* count(*): no column needed, rows come from the header (or, for
	 * .xpt, from parsing one variable) */
	bool		count_only;
	int64		count_rows;		/* -1 until the header is read */
} SasScanState;

static void
sasBeginForeignScan(ForeignScanState *node, int eflags)
{
	ForeignScan *plan = (ForeignScan *) node->ss.ps.plan;
	SasScanState *ss = palloc0(sizeof(SasScanState));

	node->fdw_state = ss;
	ss->reader = reader_new(node->ss.ss_currentRelation, plan->fdw_private);
	ss->count_only = !ss->reader->any_needed;
	ss->count_rows = -1;
	ss->next_batch = SAS_FIRST_BATCH;
	if (eflags & EXEC_FLAG_EXPLAIN_ONLY)
		return;
	ss->reader->ts = tuplestore_begin_heap(false, false, work_mem);
	ss->mslot = MakeSingleTupleTableSlot(ss->reader->tupdesc,
										 &TTSOpsMinimalTuple);
}

/* Parse the next batch, appending to the tuplestore. */
static void
load_next_batch(SasScanState *ss)
{
	SasReader  *r = ss->reader;
	MemoryContext old = MemoryContextSwitchTo(r->scancxt);

	reader_run(r, ss->next_offset, ss->next_batch);
	MemoryContextSwitchTo(old);

	/*
	 * A short batch means the end of the file.  (The header's row count
	 * can't tell: with a row limit set, ReadStat reports the limit there.)
	 */
	ss->next_offset += r->batch_rows;
	if (r->batch_rows < ss->next_batch)
		ss->eof = true;
	ss->next_batch = Min(ss->next_batch * SAS_BATCH_GROWTH, SAS_MAX_BATCH);
}

static TupleTableSlot *
sasIterateForeignScan(ForeignScanState *node)
{
	SasScanState *ss = (SasScanState *) node->fdw_state;
	SasReader  *r = ss->reader;
	TupleTableSlot *slot = node->ss.ss_ScanTupleSlot;

	ExecClearTuple(slot);

	if (ss->count_only)
	{
		if (ss->count_rows < 0)
		{
			SasMeta		meta;
			char	   *err;

			if (!sas_read_meta(r->opts.path, r->opts.encoding, false, &meta, &err))
				ereport(ERROR,
						(errcode(ERRCODE_DATA_CORRUPTED),
						 errmsg("could not read SAS file \"%s\": %s",
								r->opts.path, err)));
			if (meta.row_count >= 0)
				ss->count_rows = meta.row_count;
			else
			{
				MemoryContext old = MemoryContextSwitchTo(r->scancxt);

				r->count_sink = true;
				r->rows = 0;
				reader_run(r, 0, 0);
				MemoryContextSwitchTo(old);
				ss->count_rows = r->rows;
			}
		}
		if (ss->read >= ss->count_rows)
			return slot;
		ss->read++;
		memset(slot->tts_isnull, true, sizeof(bool) * r->natts);
		ExecStoreVirtualTuple(slot);
		return slot;
	}

	/*
	 * Never read past the end of the tuplestore: a read pointer that hits
	 * EOF would not see rows appended by the next batch.
	 */
	while (ss->read >= tuplestore_tuple_count(r->ts))
	{
		if (ss->eof)
			return slot;
		load_next_batch(ss);
	}

	/*
	 * Fetch in the scan's long-lived context.  We are called in the
	 * per-tuple context, which is reset after every row; once the
	 * tuplestore has spilled to disk, the tuple it reads back is allocated
	 * in the current context and owned (later freed) by mslot, so reading
	 * it in the per-tuple context would free it twice.
	 */
	{
		MemoryContext old = MemoryContextSwitchTo(r->scancxt);
		bool		found = tuplestore_gettupleslot(r->ts, true, false, ss->mslot);

		MemoryContextSwitchTo(old);
		if (!found)
			elog(ERROR, "sas_fdw: tuplestore ended early");
	}
	ss->read++;
	slot_getallattrs(ss->mslot);
	memcpy(slot->tts_values, ss->mslot->tts_values, sizeof(Datum) * r->natts);
	memcpy(slot->tts_isnull, ss->mslot->tts_isnull, sizeof(bool) * r->natts);
	ExecStoreVirtualTuple(slot);
	return slot;
}

/* Rows already parsed are kept: a rescan replays them, then reads on. */
static void
sasReScanForeignScan(ForeignScanState *node)
{
	SasScanState *ss = (SasScanState *) node->fdw_state;

	ss->read = 0;
	if (!ss->count_only)
		tuplestore_rescan(ss->reader->ts);
}

static void
sasEndForeignScan(ForeignScanState *node)
{
	SasScanState *ss = (SasScanState *) node->fdw_state;

	if (ss == NULL || ss->reader->ts == NULL)
		return;
	tuplestore_end(ss->reader->ts);
	ExecDropSingleTupleTableSlot(ss->mslot);
}

static void
sasExplainForeignScan(ForeignScanState *node, ExplainState *es)
{
	SasScanState *ss = (SasScanState *) node->fdw_state;
	struct stat st;

	ExplainPropertyText("SAS File", ss->reader->opts.path, es);
	if (es->costs && stat(ss->reader->opts.path, &st) == 0)
		ExplainPropertyInteger("SAS File Size", "b", (int64) st.st_size, es);
}

/* ----------------------------------------------------------------------
 * ANALYZE
 * ----------------------------------------------------------------------
 */
static int
sas_acquire_sample_rows(Relation onerel, int elevel, HeapTuple *rows,
						int targrows, double *totalrows, double *totaldeadrows)
{
	TupleDesc	tupdesc = RelationGetDescr(onerel);
	List	   *all = NIL;
	SasReader  *r;
	MemoryContext samplecxt = CurrentMemoryContext;
	MemoryContext tmp = AllocSetContextCreate(CurrentMemoryContext,
											  "sas_fdw analyze",
											  ALLOCSET_DEFAULT_SIZES);
	MemoryContext old = MemoryContextSwitchTo(tmp);

	for (int i = 1; i <= tupdesc->natts; i++)
		all = lappend_int(all, i);
	r = reader_new(onerel, all);
	r->analyze = true;
	r->sample = rows;
	r->targrows = targrows;
	r->rowstoskip = -1;
	r->samplecxt = samplecxt;
	reservoir_init_selection_state(&r->rstate, targrows);

	reader_run(r, 0, 0);

	*totalrows = (double) r->rows;
	*totaldeadrows = 0;
	MemoryContextSwitchTo(old);
	targrows = r->numrows;
	MemoryContextDelete(tmp);

	ereport(elevel,
			(errmsg("\"%s\": file contains %.0f rows; %d rows in sample",
					RelationGetRelationName(onerel), *totalrows, targrows)));
	return targrows;
}

static bool
sasAnalyzeForeignTable(Relation relation, AcquireSampleRowsFunc *func,
					   BlockNumber *totalpages)
{
	SasTableOptions opts;
	struct stat st;

	get_table_options(RelationGetRelid(relation), &opts);
	if (stat(opts.path, &st) < 0)
	{
		ereport(WARNING,
				(errcode_for_file_access(),
				 errmsg("could not stat file \"%s\": %m", opts.path)));
		return false;
	}
	*totalpages = Max(1, (st.st_size + (BLCKSZ - 1)) / BLCKSZ);
	*func = sas_acquire_sample_rows;
	return true;
}

/* ----------------------------------------------------------------------
 * IMPORT FOREIGN SCHEMA: one table per *.sas7bdat / *.xpt in the directory
 * ----------------------------------------------------------------------
 * The remote schema name is ignored.  LIMIT TO / EXCEPT name tables, i.e.
 * lowercased file names without the extension.  A file that can't be read
 * is skipped with a WARNING instead of failing the whole import.
 */
/*
 * Data sets in a transport file: member header records, which start on an
 * 80-byte boundary.  (A data row could in theory hold the same 80 bytes at
 * a record boundary; a false count only makes IMPORT skip the file.)
 */
static int
xport_member_count(const char *path)
{
	static const char v5[] = "HEADER RECORD*******MEMBER  HEADER RECORD!!!!!!!";
	static const char v8[] = "HEADER RECORD*******MEMBV8  HEADER RECORD!!!!!!!";
	char	   *buf = palloc(80 * 1024);
	int			count = 0;
	int			fd = OpenTransientFile(path, O_RDONLY | PG_BINARY);
	ssize_t		n;

	if (fd < 0)
		return 0;
	while ((n = read(fd, buf, 80 * 1024)) > 0)
	{
		CHECK_FOR_INTERRUPTS();
		for (ssize_t off = 0; off + 80 <= n; off += 80)
			if (memcmp(buf + off, v5, sizeof(v5) - 1) == 0 ||
				memcmp(buf + off, v8, sizeof(v8) - 1) == 0)
				count++;
		if (n % 80 != 0)
			break;				/* short read: not on a record boundary */
	}
	CloseTransientFile(fd);
	pfree(buf);
	return count;
}

static int
cmp_cstring(const ListCell *a, const ListCell *b)
{
	return strcmp((const char *) lfirst(a), (const char *) lfirst(b));
}

static bool
table_wanted(ImportForeignSchemaStmt *stmt, const char *tablename)
{
	ListCell   *lc;
	bool		listed = false;

	if (stmt->list_type == FDW_IMPORT_SCHEMA_ALL)
		return true;
	foreach(lc, stmt->table_list)
	{
		RangeVar   *rv = (RangeVar *) lfirst(lc);

		if (strcmp(rv->relname, tablename) == 0)
		{
			listed = true;
			break;
		}
	}
	return (stmt->list_type == FDW_IMPORT_SCHEMA_LIMIT_TO) ? listed : !listed;
}

static List *
sasImportForeignSchema(ImportForeignSchemaStmt *stmt, Oid serverOid)
{
	ForeignServer *server = GetForeignServer(serverOid);
	char	   *dir = server_directory(server);
	char	   *encoding = NULL;
	List	   *files = NIL;
	List	   *tables = NIL;
	List	   *commands = NIL;
	DIR		   *d;
	struct dirent *de;
	ListCell   *lc;

	sas_require_utf8();
	check_file_privilege();

	foreach(lc, stmt->options)
	{
		DefElem    *def = (DefElem *) lfirst(lc);

		ereport(ERROR,
				(errcode(ERRCODE_FDW_INVALID_OPTION_NAME),
				 errmsg("invalid IMPORT FOREIGN SCHEMA option \"%s\"",
						def->defname)));
	}
	foreach(lc, server->options)
	{
		DefElem    *def = (DefElem *) lfirst(lc);

		if (strcmp(def->defname, "encoding") == 0)
			encoding = defGetString(def);
	}

	d = AllocateDir(dir);
	while ((de = ReadDir(d, dir)) != NULL)
	{
		char	   *path;
		struct stat st;

		if (de->d_name[0] == '.' || sas_file_kind(de->d_name, NULL) == SAS_FILE_NONE)
			continue;
		path = psprintf("%s/%s", dir, de->d_name);
		if (stat(path, &st) == 0 && S_ISREG(st.st_mode))
			files = lappend(files, pstrdup(de->d_name));
	}
	FreeDir(d);
	list_sort(files, cmp_cstring);

	foreach(lc, files)
	{
		char	   *filename = (char *) lfirst(lc);
		size_t		stemlen;
		SasFileKind fkind = sas_file_kind(filename, &stemlen);
		char	   *tablename;
		char	   *err;
		SasMeta		meta;
		StringInfoData buf;
		List	   *colnames = NIL;
		ListCell   *vc;
		bool		dup = false;

		if (!pg_verify_mbstr(PG_UTF8, filename, strlen(filename), true))
		{
			ereport(WARNING,
					(errmsg("skipping a file whose name is not valid UTF-8")));
			continue;
		}
		tablename = downcase_identifier(filename, stemlen, false, true);
		if (!table_wanted(stmt, tablename))
			continue;
		foreach(vc, tables)
			if (strcmp((char *) lfirst(vc), tablename) == 0)
				dup = true;
		if (dup)
		{
			ereport(WARNING,
					(errmsg("skipping \"%s\": table name \"%s\" is already used by another file",
							filename, tablename)));
			continue;
		}

		if (!sas_read_meta(psprintf("%s/%s", dir, filename), encoding, true,
						   &meta, &err))
		{
			ereport(WARNING,
					(errmsg("skipping \"%s\": %s", filename, err)));
			continue;
		}
		if (fkind == SAS_FILE_XPORT)
		{
			int			members = xport_member_count(psprintf("%s/%s", dir, filename));

			if (members > 1)
			{
				ereport(WARNING,
						(errmsg("skipping \"%s\": it holds %d data sets, and sas_fdw reads transport files with one",
								filename, members)));
				continue;
			}
		}
		tables = lappend(tables, tablename);

		initStringInfo(&buf);
		appendStringInfo(&buf, "CREATE FOREIGN TABLE %s (",
						 quote_identifier(tablename));
		foreach(vc, meta.vars)
		{
			SasVarInfo *v = (SasVarInfo *) lfirst(vc);
			char	   *colname = downcase_identifier(v->name, strlen(v->name),
													  false, true);
			ListCell   *cc;
			int			n = 1;

			/* SAS names are unique case-insensitively; be safe anyway */
			for (;;)
			{
				bool		taken = false;

				foreach(cc, colnames)
					if (strcmp((char *) lfirst(cc), colname) == 0)
						taken = true;
				if (!taken)
					break;
				colname = psprintf("%s_%d", downcase_identifier(v->name,
																strlen(v->name),
																false, true),
								   ++n);
			}
			colnames = lappend(colnames, colname);

			appendStringInfo(&buf, "%s\n  %s %s OPTIONS (sas_name %s",
							 (vc == list_head(meta.vars)) ? "" : ",",
							 quote_identifier(colname), sas_kind_pgtype(v->kind),
							 quote_literal_cstr(v->name));
			if (v->format)
				appendStringInfo(&buf, ", sas_format %s",
								 quote_literal_cstr(v->format));
			if (v->label)
				appendStringInfo(&buf, ", sas_label %s",
								 quote_literal_cstr(v->label));
			appendStringInfoChar(&buf, ')');
		}
		appendStringInfo(&buf, "\n) SERVER %s OPTIONS (filename %s)",
						 quote_identifier(server->servername),
						 quote_literal_cstr(filename));
		commands = lappend(commands, buf.data);
	}
	return commands;
}

/* ----------------------------------------------------------------------
 * Handler
 * ----------------------------------------------------------------------
 */
PG_FUNCTION_INFO_V1(sas_fdw_handler);

Datum
sas_fdw_handler(PG_FUNCTION_ARGS)
{
	FdwRoutine *routine = makeNode(FdwRoutine);

	routine->GetForeignRelSize = sasGetForeignRelSize;
	routine->GetForeignPaths = sasGetForeignPaths;
	routine->GetForeignPlan = sasGetForeignPlan;
	routine->BeginForeignScan = sasBeginForeignScan;
	routine->IterateForeignScan = sasIterateForeignScan;
	routine->ReScanForeignScan = sasReScanForeignScan;
	routine->EndForeignScan = sasEndForeignScan;
	routine->ExplainForeignScan = sasExplainForeignScan;
	routine->AnalyzeForeignTable = sasAnalyzeForeignTable;
	routine->ImportForeignSchema = sasImportForeignSchema;

	PG_RETURN_POINTER(routine);
}
