#!/bin/sh
# --compare on synthetic MTOPTM02/MTOPTM01 recordings with known values.
set -eu
LC_ALL=C
export LC_ALL
bin=${BIN:-./mtop}
case "$bin" in /*) ;; *) bin="./$bin" ;; esac
dir=$(mktemp -d)
trap 'rm -rf "$dir"' EXIT
fail() {
    echo "FAIL compare: $*" >&2
    exit 1
}

u64() {
    if [ "$1" = unk ]; then
        printf '\377\377\377\377\377\377\377\377'
        return
    fi
    u_v=$1
    u_i=0
    while [ "$u_i" -lt 8 ]; do
        u_b=$((u_v % 256))
        printf "\\$(printf '%03o' "$u_b")"
        u_v=$((u_v / 256))
        u_i=$((u_i + 1))
    done
}
name32() {
    n_s=$1
    printf '%s' "$n_s"
    n_i=${#n_s}
    while [ "$n_i" -lt 32 ]; do
        printf '\000'
        n_i=$((n_i + 1))
    done
}
# pid cpu rss read write name
row() {
    u64 "$1"
    u64 1
    u64 "$2"
    u64 "$3"
    u64 "$4"
    u64 "$5"
    name32 "$6"
}
# elapsed count cpu ram gpu disk rx tx psi_cpu psi_mem psi_io
h2() {
    u64 1733780000000
    u64 "$1"
    u64 "$2"
    u64 "$3"
    u64 "$4"
    u64 "$5"
    u64 "$6"
    u64 "$7"
    u64 "$8"
    u64 "$9"
    shift 9
    u64 "$1"
    u64 "$2"
}
# elapsed count cpu ram gpu disk rx tx (no PSI in MTOPTM01)
h1() {
    u64 1733780000000
    u64 "$1"
    u64 "$2"
    u64 "$3"
    u64 "$4"
    u64 "$5"
    u64 "$6"
    u64 "$7"
    u64 "$8"
}

a=$dir/a.mtop
b=$dir/b.mtop
q='a"b'
ctl=$(printf 'c\001d')

# A: 20 samples, 1..20 s. CPU 1.0..20.0% (mean 10.5, p95 19.0, max 20.0).
# RAM 40%, DISK 10%, GPU unknown, RX unknown, TX 0, PSI CPU 5%, PSI MEM
# unknown, PSI IO 20%. "partial" only appears in the first 4 frames.
{
    printf MTOPTM02
    i=1
    while [ "$i" -le 20 ]; do
        elapsed=$(((i - 1) * 1000))
        cpu=$((i * 10))
        count=5
        if [ "$i" -le 4 ]; then
            count=6
        fi
        h2 "$elapsed" "$count" "$cpu" 400 unk 100 unk 0 50 unk 200
        row 10 100 1000 100 50 worker
        row 11 50 500 0 0 worker
        row 20 200 2048 10 20 gone
        row 30 10 512 0 0 "$q"
        row 40 20 256 unk unk "$ctl"
        if [ "$i" -le 4 ]; then
            row 50 100 1024 0 0 partial
        fi
        i=$((i + 1))
    done
} > "$a"

# B: 5 samples, 0..8 s. CPU 30..70% (mean 50.0, p95 70.0, max 70.0).
# RAM 60%, DISK 30%, GPU unknown, RX 1000 B/s, TX 100 B/s, PSI CPU 15%,
# PSI MEM unknown, PSI IO 20%.
{
    printf MTOPTM02
    i=1
    while [ "$i" -le 5 ]; do
        elapsed=$(((i - 1) * 2000))
        cpu=$((200 + i * 100))
        h2 "$elapsed" 3 "$cpu" 600 unk 300 1000 100 150 unk 200
        row 10 200 2000 200 100 worker
        row 60 100 8192 unk unk new
        row 70 40 512 0 0 "$q"
        i=$((i + 1))
    done
} > "$b"

{ printf MTOPTM01; h1 0 1 100 200 unk 100 500 500; row 10 100 1000 0 0 worker; } > "$dir/legacy.mtop"

# ---- text output ------------------------------------------------------
"$bin" --compare "$a" "$b" > "$dir/text"
grep -F "Baseline A: $a" "$dir/text" >/dev/null || fail "missing A header"
grep -F "20 samples" "$dir/text" >/dev/null || fail "missing A samples"
grep -F "19.0s" "$dir/text" >/dev/null || fail "missing A duration"
grep '^METRIC' "$dir/text" | grep -q 'A mean' || fail "missing table header"
grep '^CPU' "$dir/text" | grep -q '10.5' || fail "A CPU mean"
grep '^CPU' "$dir/text" | grep -q '50.0' || fail "B CPU mean"
grep '^CPU' "$dir/text" | grep -q '+39.5 pp' || fail "CPU change"
grep '^CPU' "$dir/text" | grep -q '19.0' || fail "A CPU p95"
grep '^CPU' "$dir/text" | grep -q '70.0' || fail "B CPU p95/max"
grep '^RAM' "$dir/text" | grep -q '+20.0 pp' || fail "RAM change"
grep '^TX' "$dir/text" | grep -q 'new' || fail "rate new"
grep '^RX' "$dir/text" | grep -q '1.0K' || fail "RX B value"
if grep '^GPU' "$dir/text" | grep -q 'null'; then
    fail "text table contains JSON"
fi
[ "$(grep '^GPU' "$dir/text" | tr -cd '-' | wc -c)" -ge 7 ] ||
    fail "unknown GPU not printed as -"
grep -F 'a"b' "$dir/text" >/dev/null || fail "printable quote lost"
grep -F 'c?d' "$dir/text" >/dev/null || fail "control byte not sanitized"
if grep -F "$ctl" "$dir/text" >/dev/null; then
    fail "control byte leaked into text output"
fi
grep 'gone' "$dir/text" >/dev/null || fail "gone process not marked"
grep 'new' "$dir/text" >/dev/null || fail "new process not marked"
grep '^gone ' "$dir/text" >/dev/null || fail "gone missing from CPU table"
grep '^new ' "$dir/text" >/dev/null || fail "new missing from CPU table"

# ---- JSON output ------------------------------------------------------
"$bin" --compare "$a" "$b" --json > "$dir/out.json"
[ "$(wc -l < "$dir/out.json")" = 1 ] || fail "JSON is not one line"
grep -F '"samples":20' "$dir/out.json" >/dev/null || fail "JSON A samples"
grep -F '"duration_s":19.000' "$dir/out.json" >/dev/null || fail "JSON A duration"
grep -F '"cpu":{"unit":"percent","a":{"mean":10.5,"p95":19.0,"max":20.0},"b":{"mean":50.0,"p95":70.0,"max":70.0}}' \
    "$dir/out.json" >/dev/null || fail "JSON CPU stats"
grep -F '"gpu":{"unit":"percent","a":null,"b":null}' \
    "$dir/out.json" >/dev/null || fail "JSON unknown GPU"
grep -F '"psi_mem":{"unit":"percent","a":null,"b":null}' \
    "$dir/out.json" >/dev/null || fail "JSON unknown PSI MEM"
grep -F '"rx":{"unit":"bytes/s","a":null,"b":{"mean":1000.0,"p95":1000.0,"max":1000.0}}' \
    "$dir/out.json" >/dev/null || fail "JSON RX unknown/known"
grep -F '{"name":"worker","a":{"cpu_mean":15.0,"rss_max":1500,"io_mean":150.0},"b":{"cpu_mean":20.0,"rss_max":2000,"io_mean":300.0}}' \
    "$dir/out.json" >/dev/null || fail "JSON worker"
grep -F '{"name":"new","a":null,"b":{"cpu_mean":10.0,"rss_max":8192,"io_mean":null}}' \
    "$dir/out.json" >/dev/null || fail "JSON new process"
grep -F '{"name":"gone","a":{"cpu_mean":20.0,"rss_max":2048,"io_mean":30.0},"b":null}' \
    "$dir/out.json" >/dev/null || fail "JSON gone process"
grep -F '{"name":"partial","a":{"cpu_mean":2.0,"rss_max":1024,"io_mean":0.0},"b":null}' \
    "$dir/out.json" >/dev/null || fail "JSON partial process"
grep -F '"name":"a\"b"' "$dir/out.json" >/dev/null || fail "JSON quote escape"
grep -F '"name":"c\u0001d"' "$dir/out.json" >/dev/null || fail "JSON control escape"
if grep -F "$ctl" "$dir/out.json" >/dev/null; then
    fail "control byte leaked into JSON output"
fi

if command -v python3 >/dev/null 2>&1; then
    python3 - "$dir/out.json" <<'PY'
import json, sys

with open(sys.argv[1], encoding="utf-8") as f:
    d = json.load(f)
assert d["a"]["samples"] == 20 and d["b"]["samples"] == 5
assert d["metrics"]["cpu"]["a"] == {"mean": 10.5, "p95": 19.0, "max": 20.0}
assert d["metrics"]["cpu"]["b"] == {"mean": 50.0, "p95": 70.0, "max": 70.0}
assert d["metrics"]["gpu"]["a"] is None and d["metrics"]["gpu"]["b"] is None
assert d["metrics"]["tx"]["a"]["mean"] == 0.0
assert d["metrics"]["rx"]["a"] is None
names = [p["name"] for p in d["processes"]]
assert names[:6] == ["gone", "new", "worker", 'a"b', "c\001d", "partial"], names
by_name = {p["name"]: p for p in d["processes"]}
assert by_name["worker"]["a"]["cpu_mean"] == 15.0
assert by_name["worker"]["b"]["io_mean"] == 300.0
assert by_name["new"]["a"] is None
assert by_name["gone"]["b"] is None
assert by_name["c\001d"]["a"]["io_mean"] is None
PY
fi

# Locale must not change numeric formatting.
LC_ALL=C "$bin" --compare "$a" "$b" --json > "$dir/locale.json"
if LC_NUMERIC=de_DE.UTF-8 "$bin" --compare "$a" "$b" --json > "$dir/locale2.json"; then
    cmp -s "$dir/out.json" "$dir/locale2.json" || fail "locale changed JSON numbers"
fi

# MTOPTM01 legacy recording: PSI is unknown.
"$bin" --compare "$dir/legacy.mtop" "$b" --json > "$dir/legacy.json"
grep -F '"psi_cpu":{"unit":"percent","a":null,"b":' "$dir/legacy.json" >/dev/null ||
    fail "legacy PSI should be unknown"
grep -F '"cpu":{"unit":"percent","a":{"mean":10.0,"p95":10.0,"max":10.0},' \
    "$dir/legacy.json" >/dev/null || fail "legacy CPU stats"

# An unknown I/O rate (the first sample of a process) is not a zero: the
# same 100 B/s must give the same mean whatever the length.
for frames in 2 5; do
    {
        printf MTOPTM02
        i=0
        while [ $i -lt $frames ]; do
            h2 $((i * 1000)) 1 0 0 0 0 0 0 0 0 0
            if [ $i = 0 ]; then row 1 0 1 unk unk io; else row 1 0 1 60 40 io; fi
            i=$((i + 1))
        done
    } > "$dir/io$frames"
done
"$bin" --compare "$dir/io2" "$dir/io5" --json > "$dir/io.json"
test "$(grep -o '"io_mean":100.0' "$dir/io.json" | wc -l)" = 2 || fail "unknown I/O counted as zero"

# A broken mtoprc must not matter: compare runs before configuration.
mkdir -p "$dir/xdg/mtop"
printf 'delay = not-a-number\n' > "$dir/xdg/mtop/mtoprc"
XDG_CONFIG_HOME="$dir/xdg" HOME="$dir" "$bin" --compare "$a" "$b" --json \
    > "$dir/broken.json"
cmp -s "$dir/out.json" "$dir/broken.json" || fail "mtoprc affected compare"

# ---- errors -----------------------------------------------------------
expect_code() {
    want=$1
    shift
    set +e
    "$bin" "$@" > "$dir/errout" 2> "$dir/err"
    rc=$?
    set -e
    [ "$rc" = "$want" ] || fail "exit $rc (want $want): $*"
    [ ! -s "$dir/errout" ] || fail "unexpected stdout: $*"
    [ -s "$dir/err" ] || fail "missing error message: $*"
}
expect_code 1 --compare "$a"
expect_code 1 --compare "$a" "$b" extra
head -c 100 "$a" > "$dir/truncated"
expect_code 2 --compare "$dir/truncated" "$b"
expect_code 2 --compare "$a" "$dir/truncated"
expect_code 2 --compare "$a" "$dir/missing"
expect_code 1 --compare "$a" "$b" --record "$dir/rec"
expect_code 1 --compare "$a" "$b" --replay "$b"
expect_code 1 --compare "$a" "$b" --diagnose
expect_code 1 --compare "$a" "$b" --guard
expect_code 1 --compare "$a" "$b" --rule "name:x cpu > 1 -> notify"
expect_code 1 --compare "$a" "$b" --csv
expect_code 1 --compare "$a" "$b" --bench 1
expect_code 1 --compare "$a" "$b" --bench-draw 1
expect_code 1 --compare "$a" "$b" -n 1
expect_code 1 --compare "$a" "$b" -d 1
expect_code 1 --compare "$a" "$b" -p 1
expect_code 1 --compare "$a" "$b" --guard-log "$dir/log"
expect_code 1 --compare "$a" "$b" --list-profiles
expect_code 1 --compare "$a" "$b" -H
expect_code 1 --compare "$a" "$b" --tree

echo 'ok   compare recordings'
