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
# JSON output has a wall-clock "time" field; fix it so expected files are
# stable. output.c reads this variable (see README).
export MTOP_FAKE_TIME=${MTOP_FAKE_TIME:-1733780000.123}

if [ ! -x "$BIN" ]; then
    echo "error: $BIN is not executable (run make first)" >&2
    exit 1
fi
if [ ! -d "$FIXTURES" ]; then
    echo "error: $FIXTURES not found" >&2
    exit 1
fi

cd "$ROOT" || exit 1    # cases name files relative to the tree
mkdir -p "$EXPECTED"
TMP=${TMPDIR:-/tmp}
out=$TMP/mtop-test-out.$$
err=$TMP/mtop-test-err.$$
tmp_root=
trap 'rm -f "$out" "$err"; [ -z "$tmp_root" ] || rm -rf "$tmp_root"' EXIT HUP INT TERM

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
# one line, to run a fixture with non-default options. JSON and CSV output
# does not start with the clock line, so its first line is kept.
for c in "$ROOT"/tests/cases/*.args; do
    [ -f "$c" ] || continue
    name=$(basename "$c" .args)
    set -- $(cat "$c")
    dir=$FIXTURES/$1
    shift
    want=$EXPECTED/$name.txt
    total=$((total + 1))
    machine=0
    case " $* " in
        *" --json "*|*" --csv "*) machine=1 ;;
    esac
    if ! MTOP_PROC_ROOT=$dir "$BIN" -b -n 1 "$@" >"$out" 2>"$err" || [ -s "$err" ]; then
        echo "FAIL $name: mtop failed or wrote to stderr" >&2
        cat "$err" >&2
        failed=$((failed + 1))
        continue
    fi
    if [ "$machine" = 1 ]; then
        cp "$out" "$out.body"
    else
        tail -n +2 "$out" | sed '${/^$/d;}' >"$out.body"
    fi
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

# Error cases: tests/cases/<case>.errargs holds "<fixture> <mtop args...>"
# that must be refused with exit code 2 before anything is drawn; stderr
# is compared with tests/expected/<case>.err (layout errors with a caret).
for c in "$ROOT"/tests/cases/*.errargs; do
    [ -f "$c" ] || continue
    name=$(basename "$c" .errargs)
    set -- $(cat "$c")
    dir=$FIXTURES/$1
    shift
    want=$EXPECTED/$name.err
    total=$((total + 1))
    MTOP_PROC_ROOT=$dir "$BIN" -b -n 1 "$@" >"$out" 2>"$err"
    rc=$?
    if [ "$rc" -ne 2 ] || [ -s "$out" ]; then
        echo "FAIL $name: expected exit code 2 and no output, got $rc" >&2
        failed=$((failed + 1))
        continue
    fi
    if [ "$UPDATE" = 1 ]; then
        cp "$err" "$want"
        echo "updated $name"
    elif [ -f "$want" ] && diff -u "$want" "$err" >"$out.diff"; then
        echo "ok   $name"
    else
        echo "FAIL $name:" >&2
        [ -f "$out.diff" ] && cat "$out.diff" >&2
        failed=$((failed + 1))
    fi
done

rm -f "$out.body" "$out.diff"

# Saved profiles: --profile applies a file from
# $XDG_CONFIG_HOME/mtop/profiles on top of mtoprc, --list-profiles names
# them and a missing profile is a clear error.
name=profile-overlay
total=$((total + 1))
tmp_root=$(mktemp -d)
mkdir -p "$tmp_root/mtop/profiles"
cat >"$tmp_root/mtop/profiles/integ.rc" <<'EOF'
# only the differences
columns = pid command
sort = -pid
EOF
if ! MTOP_PROC_ROOT=$FIXTURES/basic XDG_CONFIG_HOME=$tmp_root HOME=$tmp_root \
        "$BIN" -b -n 1 --profile integ >"$out" 2>"$err" || [ -s "$err" ]; then
    echo "FAIL $name: mtop --profile failed or wrote to stderr" >&2
    cat "$err" >&2
    failed=$((failed + 1))
else
    tail -n +2 "$out" | sed '${/^$/d;}' >"$out.body"
    first_pid=$(awk '$1 ~ /^[0-9]+$/ { print $1; exit }' "$out.body")
    if ! grep -q 'PID COMMAND' "$out.body"; then
        echo "FAIL $name: profile columns were not applied" >&2
        failed=$((failed + 1))
    elif [ "$first_pid" != 8 ]; then
        echo "FAIL $name: profile sort was not applied (first PID $first_pid)" >&2
        failed=$((failed + 1))
    else
        echo "ok   $name"
    fi
fi
if ! XDG_CONFIG_HOME=$tmp_root HOME=$tmp_root "$BIN" --list-profiles \
        >"$out" 2>"$err" || [ -s "$err" ] || [ "$(cat "$out")" != integ ]; then
    echo "FAIL $name: --list-profiles did not print integ" >&2
    failed=$((failed + 1))
fi
# The mtoprc key selects the profile too, and --profile "" turns it off.
printf 'profile = integ\n' >"$tmp_root/mtop/mtoprc"
if ! MTOP_PROC_ROOT=$FIXTURES/basic XDG_CONFIG_HOME=$tmp_root HOME=$tmp_root \
        "$BIN" -b -n 1 >"$out" 2>"$err" || [ -s "$err" ] ||
   ! grep -q 'PID COMMAND' "$out"; then
    echo "FAIL $name: the mtoprc profile key was not applied" >&2
    failed=$((failed + 1))
fi
if ! MTOP_PROC_ROOT=$FIXTURES/basic XDG_CONFIG_HOME=$tmp_root HOME=$tmp_root \
        "$BIN" -b -n 1 --profile "" >"$out" 2>"$err" || [ -s "$err" ] ||
   ! grep -q 'PID USER' "$out"; then
    echo "FAIL $name: --profile \"\" did not disable the mtoprc profile" >&2
    failed=$((failed + 1))
fi
MTOP_PROC_ROOT=$FIXTURES/basic XDG_CONFIG_HOME=$tmp_root HOME=$tmp_root \
    "$BIN" -b -n 1 --profile missing >"$out" 2>"$err"
rc=$?
if [ "$rc" -ne 1 ] || [ -s "$out" ] ||
   ! grep -q "profile 'missing' not found in" "$err"; then
    echo "FAIL $name: missing profile was not reported clearly" >&2
    cat "$err" >&2
    failed=$((failed + 1))
fi
rm -rf "$tmp_root"
tmp_root=

# `-p PID` where /proc/<pid>/stat is unreadable (hidepid=2 or a container):
# the message must say permission denied, not "no such process", and still
# exit 2. File modes do not stop root, so the case is skipped there.
if [ "$(id -u)" -eq 0 ]; then
    echo "skip p-denied (running as root: file modes do not deny access)"
else
    name=p-denied
    want=$EXPECTED/$name.err
    total=$((total + 1))
    tmp_root=$(mktemp -d)
    cp -R "$FIXTURES/basic/." "$tmp_root/"
    chmod 000 "$tmp_root/3/stat"
    MTOP_PROC_ROOT=$tmp_root "$BIN" -b -n 1 -p 3 >"$out" 2>"$err"
    rc=$?
    chmod 600 "$tmp_root/3/stat"
    if [ "$rc" -ne 2 ] || [ -s "$out" ]; then
        echo "FAIL $name: expected exit code 2 and no output, got $rc" >&2
        cat "$err" >&2
        failed=$((failed + 1))
    elif [ "$UPDATE" = 1 ]; then
        cp "$err" "$want"
        echo "updated $name"
    elif [ -f "$want" ] && diff -u "$want" "$err" >"$out.diff"; then
        echo "ok   $name"
    else
        echo "FAIL $name:" >&2
        [ -f "$out.diff" ] && cat "$out.diff" >&2
        failed=$((failed + 1))
    fi
    rm -rf "$tmp_root"
    tmp_root=
fi

if [ "$failed" -ne 0 ]; then
    echo "$failed de $total fixtures fallaron" >&2
    exit 1
fi
if [ "$UPDATE" = 1 ]; then
    echo "esperados actualizados para $total fixtures"
else
    echo "todas las fixtures pasan ($total)"
fi
