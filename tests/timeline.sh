#!/bin/sh
set -eu
bin=${BIN:-./mtop}
case "$bin" in /*) ;; *) bin="./$bin" ;; esac
dir=$(mktemp -d)
trap 'rm -rf "$dir"' EXIT
file=$dir/sample
reject() {
    if "$bin" --config /dev/null "$@" > /dev/null 2>&1; then
        echo "Unexpected success: $*" >&2
        exit 1
    fi
}
"$bin" --config /dev/null --proc-root tests/fixtures/basic --sys-root tests/fixtures/sysdata/sys \
    -b -n 2 -d 0.1 --record "$file" >/dev/null
reject --record "$file" -b
reject --history 61 -b
reject --history invalid -b
reject --replay "$file" --record "$dir/other"
reject --replay "$file" -- touch "$dir/spawned"
test ! -e "$dir/spawned"
"$bin" --config /dev/null -b --replay "$file" > "$dir/out"
test "$(grep -c 'tasks 8' "$dir/out")" = 2
head -c 100 "$file" > "$dir/truncated"
reject -b --replay "$dir/truncated"
reject -b --replay "$dir/out"
reject --diagnose --history 0
reject --diagnose --csv
reject --exit-code -b
reject --replay "$file" --json
reject --diagnose --rule invalid
"$bin" --config /dev/null --diagnose --replay "$file" > "$dir/report"
test "$(grep -c 'collecting trends' "$dir/report")" = 2
# MTOPTM01 used the same first 72 header bytes, with no PSI or tasks here.
{ printf MTOPTM01; dd if=/dev/zero bs=72 count=1 2>/dev/null; } > "$dir/legacy"
"$bin" --config /dev/null --diagnose --replay "$dir/legacy" | grep -q '0 alerts'
# JSON lines and the exit status: no alert here, then one forced by a limit
"$bin" --config /dev/null --diagnose --exit-code --json --replay "$file" > "$dir/json"
test "$(grep -c '"status":"collecting".*"alerts":\[\]}$' "$dir/json")" = 2
"$bin" --config /dev/null --diagnose --json --replay "$dir/legacy" | grep -q '"psi_cpu":null'
le64() { # value: eight little-endian bytes
    v=$1; i=0
    while [ $i -lt 8 ]; do
        printf "\\$(printf %03o $((v % 256)))"; v=$((v / 256)); i=$((i + 1))
    done
}
{ # four samples in 15 s with 60.0 % CPU and nothing else
    printf MTOPTM02
    for ms in 0 5000 10000 15000; do
        for n in 1000 $ms 0 600 0 0 0 0 0 0 0 0; do le64 $n; done
    done
} > "$dir/busy"
"$bin" --config /dev/null --diagnose --exit-code --replay "$dir/busy" > /dev/null
echo 'alert.cpu = 55%' > "$dir/rc"
rc=0
"$bin" --config "$dir/rc" --diagnose --exit-code --json --replay "$dir/busy" > "$dir/json" || rc=$?
test $rc = 3
test "$(grep -c '"rule":"cpu","value":60.0,"limit":55.0,"unit":"percent"' "$dir/json")" = 2
"$bin" --config "$dir/rc" --diagnose --replay "$dir/busy" | grep -q '>= 55% for 15 s'
echo 'alert.seconds = 15' >> "$dir/rc"
"$bin" --config "$dir/rc" --diagnose --replay "$dir/busy" > "$dir/report"
test "$(grep -c '  1 alerts' "$dir/report")" = 1
for bad in cpu=0 cpu=101 cpu=nan cpu=5x nothing=5 seconds=off seconds=61 net_rx=5% rss_growth=-1M; do
    echo "alert.${bad%%=*} = ${bad#*=}" > "$dir/rc"
    if "$bin" --config "$dir/rc" --diagnose --replay "$dir/busy" > /dev/null 2>&1; then
        echo "Unexpected success: alert.$bad" >&2
        exit 1
    fi
done

# the guard's snapshot action, with and without a UI-less loop
export XDG_STATE_HOME="$dir/state"
rule='system memavail > 1K for 200ms -> snapshot'
"$bin" --config /dev/null -b -d 0.1 -n 8 --rule "$rule" > /dev/null 2>&1
"$bin" --config /dev/null -b -d 0.1 -n 8 --dry-run --rule "$rule" > /dev/null 2>&1
set -- "$dir"/state/mtop/incidents/auto-*.mtop
test $# = 1
test "$(stat -c %a "$1")" = 600
"$bin" --config /dev/null -b --replay "$1" > "$dir/out"
test "$(grep -c tasks "$dir/out")" = 8     # before and after the trigger
rm "$1"
"$bin" --config /dev/null -d 0.1 --guard --ttl 1 --rule "$rule" 2> /dev/null
set -- "$dir"/state/mtop/incidents/auto-*.mtop
test "$("$bin" --config /dev/null -b --replay "$1" | grep -c tasks)" -ge 5
"$bin" --config /dev/null -d 0.1 --history 0 --guard --ttl 1 --rule "$rule" 2>&1 |
    grep -c 'snapshot failed' | grep -qx 1
echo 'ok   recording, replay, diagnostics and captures' 
