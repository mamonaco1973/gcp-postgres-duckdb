#!/bin/bash
# ==============================================================================
# FILE: build_readstat.sh
# ==============================================================================
# Builds ReadStat as a static, position-independent library for sas_fdw to
# link into its shared object, so the server needs no separate libreadstat.
#
# Pinned to a dev-branch commit on purpose: the last release (v1.1.9, 2023)
# and Ubuntu 26.04's 1.1.8 cannot read SAS files with moved rows (2026-08
# fix); four of the sample files need it.
#
# Usage: build_readstat.sh [PREFIX]   (default: ./readstat-build)
# Idempotent: does nothing if PREFIX already holds the library.
# ==============================================================================

set -euo pipefail

READSTAT_REPO=https://github.com/WizardMac/ReadStat.git
READSTAT_COMMIT=0fc1b47a6728ad9f195f535bf9192e0da20e6895

HERE=$(cd "$(dirname "$0")" && pwd)
PREFIX=$(realpath -m "${1:-$HERE/readstat-build}")

if [ -f "$PREFIX/lib/libreadstat.a" ] && [ -f "$PREFIX/include/readstat.h" ]; then
  echo "NOTE: ReadStat already built in $PREFIX"
  exit 0
fi

SRC=$(mktemp -d)
trap 'rm -rf "$SRC"' EXIT

git clone -q "$READSTAT_REPO" "$SRC/ReadStat"
cd "$SRC/ReadStat"
git checkout -q "$READSTAT_COMMIT"

./autogen.sh >/dev/null
./configure -q --prefix="$PREFIX" --disable-shared --enable-static --with-pic
make -j"$(nproc)" >/dev/null
make install >/dev/null
echo "NOTE: ReadStat ${READSTAT_COMMIT:0:12} installed in $PREFIX"
