#!/bin/sh
# Batch-output regression tests against fake /proc trees.
#
#   make test                 use ./mtop
#   make test BIN=./mtop-debug
#   UPDATE=1 tests/run.sh     regenerate tests/expected/*.txt
#
# The first batch line holds the wall-clock time, so it is dropped before the
# comparison. Everything after it must match exactly.
set -u

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
BIN=${BIN:-$ROOT/mtop}
case $BIN in
    /*) ;;
    *) BIN=$ROOT/${BIN#./} ;;
esac

UPDATE=${UPDATE:-0}
FIXTURES=$ROOT/tests/fixtures
EXPECTED=$ROOT/tests/expected

export LC_ALL=C

if [ ! -x "$BIN" ]; then
    echo "error: $BIN is not executable (run make first)" >&2
    exit 1
fi
if [ ! -d "$FIXTURES" ]; then
    echo "error: $FIXTURES not found" >&2
    exit 1
fi

mkdir -p "$EXPECTED"
TMP=${TMPDIR:-/tmp}
out=$TMP/mtop-test-out.$$
err=$TMP/mtop-test-err.$$
trap 'rm -f "$out" "$err"' EXIT HUP INT TERM

failed=0
total=0

for dir in "$FIXTURES"/*/; do
    [ -d "$dir" ] || continue
    name=$(basename "$dir")
    # Subtrees used only by the unit tests are not complete /proc roots.
    if [ ! -f "$dir/stat" ] || [ ! -f "$dir/meminfo" ]; then
        echo "skip $name (not a batch fixture)"
        continue
    fi
    want=$EXPECTED/$name.txt
    total=$((total + 1))

    if ! MTOP_PROC_ROOT=$dir "$BIN" -b -n 1 >"$out" 2>"$err"; then
        echo "FAIL $name: mtop exited with an error" >&2
        cat "$err" >&2
        failed=$((failed + 1))
        continue
    fi
    if [ -s "$err" ]; then
        echo "FAIL $name: unexpected stderr" >&2
        cat "$err" >&2
        failed=$((failed + 1))
        continue
    fi

    # Drop the "mtop - HH:MM:SS up ..." line: the clock is not reproducible.
    # The trailing blank line separates frames in batch mode, not data, so it
    # is dropped too; that keeps the expected files free of a blank line at EOF.
    tail -n +2 "$out" | sed '${/^$/d;}' >"$out.body"

    if [ "$UPDATE" = 1 ]; then
        cp "$out.body" "$want"
        echo "updated $name"
        continue
    fi

    if [ ! -f "$want" ]; then
        echo "FAIL $name: missing $want (run UPDATE=1)" >&2
        failed=$((failed + 1))
    elif diff -u "$want" "$out.body" >"$out.diff"; then
        echo "ok   $name"
    else
        echo "FAIL $name:" >&2
        cat "$out.diff" >&2
        failed=$((failed + 1))
    fi
done

# Extra cases: tests/cases/<case>.args holds "<fixture> <mtop args...>" on
# one line, to run a fixture with non-default options.
for c in "$ROOT"/tests/cases/*.args; do
    [ -f "$c" ] || continue
    name=$(basename "$c" .args)
    set -- $(cat "$c")
    dir=$FIXTURES/$1
    shift
    want=$EXPECTED/$name.txt
    total=$((total + 1))
    if ! MTOP_PROC_ROOT=$dir "$BIN" -b -n 1 "$@" >"$out" 2>"$err" || [ -s "$err" ]; then
        echo "FAIL $name: mtop failed or wrote to stderr" >&2
        cat "$err" >&2
        failed=$((failed + 1))
        continue
    fi
    tail -n +2 "$out" | sed '${/^$/d;}' >"$out.body"
    if [ "$UPDATE" = 1 ]; then
        cp "$out.body" "$want"
        echo "updated $name"
    elif [ -f "$want" ] && diff -u "$want" "$out.body" >"$out.diff"; then
        echo "ok   $name"
    else
        echo "FAIL $name:" >&2
        [ -f "$out.diff" ] && cat "$out.diff" >&2
        failed=$((failed + 1))
    fi
done

rm -f "$out.body" "$out.diff"

if [ "$failed" -ne 0 ]; then
    echo "$failed de $total fixtures fallaron" >&2
    exit 1
fi
if [ "$UPDATE" = 1 ]; then
    echo "esperados actualizados para $total fixtures"
else
    echo "todas las fixtures pasan ($total)"
fi
