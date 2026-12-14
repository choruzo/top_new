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
reject --diagnose --json
reject --diagnose --rule invalid
"$bin" --config /dev/null --diagnose --replay "$file" > "$dir/report"
test "$(grep -c 'collecting trends' "$dir/report")" = 2
# MTOPTM01 used the same first 72 header bytes, with no PSI or tasks here.
{ printf MTOPTM01; dd if=/dev/zero bs=72 count=1 2>/dev/null; } > "$dir/legacy"
"$bin" --config /dev/null --diagnose --replay "$dir/legacy" | grep -q '0 alerts'
echo 'ok   recording, replay and diagnostics'
