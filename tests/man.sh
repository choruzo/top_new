#!/bin/sh
# Keep the release manual in step with the executable's public options.
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
BIN=${BIN:-$ROOT/mtop}
case $BIN in /*) ;; *) BIN=$ROOT/${BIN#./} ;; esac
scratch=$(mktemp -d)
trap 'rm -rf "$scratch"' EXIT HUP INT TERM
"$BIN" --help >"$scratch/help"
grep -oE -- '--[a-z][a-z-]*' "$scratch/help" | sort -u >"$scratch/options"
# roff uses \- for a printable minus; normalize it for the comparison.
sed 's/\\-/-/g' "$ROOT/docs/mtop.1" >"$scratch/man"
while IFS= read -r option; do
    if ! grep -E -- "$option([^a-z-]|$)" "$scratch/man" >/dev/null; then
        echo "FAIL manual: missing $option" >&2
        exit 1
    fi
done <"$scratch/options"
if command -v groff >/dev/null 2>&1; then
    groff -man -Tutf8 -ww -z "$ROOT/docs/mtop.1" 2>"$scratch/warnings"
    if [ -s "$scratch/warnings" ]; then
        cat "$scratch/warnings" >&2
        exit 1
    fi
    echo 'ok   manual (options and groff)'
else
    echo 'ok   manual options (skip groff: not installed)'
fi
