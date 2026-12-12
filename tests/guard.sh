#!/bin/sh
# Every signalled PID below is a direct child created by this script.
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
BIN=${BIN:-mtop}
HOG=${GUARD_HOG:-build/unit/guard_hog}
case $BIN in /*) ;; *) BIN=$ROOT/${BIN#./} ;; esac
case $HOG in /*) ;; *) HOG=$ROOT/${HOG#./} ;; esac
scratch=$(mktemp -d /tmp/mtop-guard-integration-XXXXXX)
watched=
cleanup() {
    if [ -n "$watched" ]; then kill "$watched" 2>/dev/null || :; wait "$watched" 2>/dev/null || :; fi
    rm -rf "$scratch"
}
trap cleanup EXIT HUP INT TERM
export HOME=$scratch XDG_CONFIG_HOME=$scratch/config XDG_RUNTIME_DIR=$scratch/runtime LC_ALL=C
mkdir -m 700 "$XDG_RUNTIME_DIR"
unset MTOP_PROC_ROOT || :

sleep 10 & watched=$!
"$BIN" --guard --guard-interval 0.05 --rule "pid:$watched cpu >= 0% for 0.2s -> term" --ttl 3 >"$scratch/out" 2>"$scratch/log"
if wait "$watched" 2>/dev/null; then echo 'FAIL sleep survived guard' >&2; exit 1; fi
watched=
grep -E "term [0-9]+ \(sleep\)" "$scratch/log" >/dev/null
printf 'ok   guard terminates its test sleep\n'

sleep 10 & watched=$!
"$BIN" --guard --dry-run --guard-interval 0.05 --rule "pid:$watched rss >= 0 -> kill" --ttl 1 >"$scratch/out" 2>"$scratch/log"
kill -0 "$watched"
grep -E 'would kill' "$scratch/log" >/dev/null
kill "$watched"; wait "$watched" 2>/dev/null || :; watched=
printf 'ok   dry run leaves its test process alive\n'

set +e
"$BIN" --guard --rule 'name:___no_match___ rss > 1G -> notify' --ttl 3 -- sh -c 'exit 3' >"$scratch/out" 2>"$scratch/log"
status=$?
set -e
[ "$status" -eq 3 ]
grep -E 'exited with status 3' "$scratch/log" >/dev/null
printf 'ok   launched command exit status\n'

set +e
"$BIN" --guard --ttl 1 -- /___mtop_missing_executable___ >"$scratch/out" 2>"$scratch/log"
status=$?
set -e
[ "$status" -eq 2 ]
grep -E 'No such file or directory' "$scratch/log" >/dev/null
printf 'ok   missing command reports exec error\n'

"$HOG" & watched=$!
"$BIN" --guard --guard-interval 0.05 --rule "pid:$watched rss > 16M for 0.1s -> term" --ttl 4 >"$scratch/out" 2>"$scratch/log"
if wait "$watched" 2>/dev/null; then echo 'FAIL memory workload survived guard' >&2; exit 1; fi
watched=
grep -E 'term .* rss .* for 0.1s' "$scratch/log" >/dev/null
printf 'ok   bounded memory workload terminated by rss\n'

# --guard-log must not follow a symlink (and must not inherit the umask).
: >"$scratch/log-real"
ln -s log-real "$scratch/log-link"
set +e
"$BIN" --guard --rule 'name:___no_match___ rss > 1G -> notify' --ttl 1 \
    --guard-log "$scratch/log-link" >"$scratch/out" 2>"$scratch/log"
status=$?
set -e
[ "$status" -eq 2 ]
grep -i 'symbolic link' "$scratch/log" >/dev/null
[ -L "$scratch/log-link" ]
[ ! -s "$scratch/log-real" ]
printf 'ok   guard log refuses to follow a symlink\n'
