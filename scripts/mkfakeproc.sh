#!/bin/sh
# Create a synthetic /proc tree with N processes, for benchmarks and manual
# testing:
#
#   scripts/mkfakeproc.sh 5000 /tmp/fakeproc
#   MTOP_PROC_ROOT=/tmp/fakeproc ./mtop --bench 20
#
# The tree is deterministic: the same N produces the same PIDs, ticks and
# names. DIR must be new or empty so an existing fixture is never mixed in.
set -eu

if [ $# -ne 2 ]; then
    echo "usage: $0 N DIR" >&2
    exit 2
fi

N=$1
DIR=$2

case $N in
    ''|*[!0-9]*) echo "error: N must be a positive integer" >&2; exit 2 ;;
esac
if [ "$N" -le 0 ]; then
    echo "error: N must be greater than zero" >&2
    exit 2
fi

if [ -d "$DIR" ] && [ -n "$(ls -A "$DIR" 2>/dev/null)" ]; then
    echo "error: $DIR exists and is not empty" >&2
    exit 1
fi
mkdir -p "$DIR"

cat >"$DIR/stat" <<'EOF'
cpu  1000 0 500 8000 500 0 0 0 0 0
cpu0 300 0 150 1900 150 0 0 0 0 0
cpu1 250 0 125 2000 125 0 0 0 0 0
cpu2 250 0 125 2000 125 0 0 0 0 0
cpu3 200 0 100 2100 100 0 0 0 0 0
intr 123456 0 0 0
ctxt 987654
btime 1700000000
processes 1
procs_running 1
procs_blocked 0
softirq 0 0 0 0 0 0 0 0 0 0 0
EOF

cat >"$DIR/meminfo" <<'EOF'
MemTotal:       16000000 kB
MemFree:         8000000 kB
MemAvailable:   12000000 kB
Buffers:          200000 kB
Cached:          3000000 kB
SwapTotal:       4000000 kB
SwapFree:        3500000 kB
SReclaimable:     300000 kB
SUnreclaim:       100000 kB
EOF

cat >"$DIR/loadavg" <<'EOF'
0.50 0.40 0.30 1/1024 4242
EOF
cat >"$DIR/uptime" <<'EOF'
86400.00 172800.00
EOF

i=1
while [ "$i" -le "$N" ]; do
    d=$DIR/$i
    mkdir "$d"

    ut=$(( (i * 37) % 10000 ))
    st=$(( (i * 11) % 5000 ))
    start=$(( i * 10 + 1 ))
    size=$(( 100 + (i * 13) % 5000 ))
    res=$(( size / 2 ))
    shr=$(( size / 10 ))
    vsize=$(( size * 4096 ))

    case $((i % 97)) in
        0) state=Z ;;
        *) case $((i % 89)) in
               0) state=D ;;
               *) case $((i % 7)) in
                      0) state=R ;;
                      *) state=S ;;
                  esac ;;
           esac ;;
    esac

    if [ $((i % 5)) -eq 0 ]; then uid=54321; else uid=0; fi

    printf '%s (fake%s) %s %s %s %s 0 -1 4194560 0 0 0 0 %s %s 0 0 20 0 1 0 %s %s %s 0 0\n' \
        "$i" "$i" "$state" "$i" "$i" "$i" "$ut" "$st" "$start" "$vsize" "$res" >"$d/stat"
    printf '%s %s %s\n' "$size" "$res" "$shr" >"$d/statm"
    printf 'Name:\tfake%s\nPid:\t%s\nPPid:\t0\nUid:\t%s\t%s\t%s\t%s\n' \
        "$i" "$i" "$uid" "$uid" "$uid" "$uid" >"$d/status"

    i=$((i + 1))
done

echo "created $N processes in $DIR"
