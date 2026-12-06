# ==============================================================================
# FILE: Makefile   (PGXS)
# ==============================================================================
# make && make install                build and install into pg_config's paths
# make installcheck                   regression tests (needs a running server)
# READSTAT_DIR=/path make             use a ReadStat built elsewhere
#
# ReadStat is linked statically (see build_readstat.sh); its symbols are hidden
# so they can't clash with another library loaded into the same backend.
# ==============================================================================

MODULE_big = sas_fdw
OBJS = src/sas_fdw.o
EXTENSION = sas_fdw
DATA = sas_fdw--1.0.sql
REGRESS = sas_fdw

READSTAT_DIR ?= $(CURDIR)/readstat-build
PG_CPPFLAGS = -I$(READSTAT_DIR)/include
SHLIB_LINK = $(READSTAT_DIR)/lib/libreadstat.a -lz -lm -Wl,--exclude-libs,ALL

PG_CONFIG ?= pg_config
PGXS := $(shell $(PG_CONFIG) --pgxs)
include $(PGXS)

$(OBJS): $(READSTAT_DIR)/include/readstat.h

$(READSTAT_DIR)/include/readstat.h:
	./build_readstat.sh $(READSTAT_DIR)
