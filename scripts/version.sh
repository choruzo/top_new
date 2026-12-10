#!/bin/sh
# One source of truth for tarball, package and release versions.
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
sed -n 's/^#define VERSION "\([^"]*\)"$/\1/p' "$ROOT/src/main.c"
