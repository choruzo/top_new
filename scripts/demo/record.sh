#!/bin/sh
# Record docs/demo.gif: mtop driven by tmux inside a throw-away Debian
# container, so the demo shows a few sample processes and nothing from the
# host. Needs tmux, docker and python3 with Pillow.
#
#   scripts/demo/record.sh [path/to/static/mtop] [out.gif]
#
# The binary must run in debian:12-slim (use a static build: make static, or
# the mtop-linux-x86_64 release file).
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
BIN=$(realpath "${1:-$ROOT/build/static/mtop-linux-x86_64}")
OUT=${2:-$ROOT/docs/demo.gif}
COLS=${COLS:-110}
ROWS=${ROWS:-30}
SESSION=mtop-demo-$$
WORK=$(mktemp -d)
FRAMES=$WORK/frames
mkdir -p "$FRAMES"

[ -x "$BIN" ] || { echo "error: $BIN is not executable" >&2; exit 1; }

cleanup() {
    [ -n "${CAP_PID:-}" ] && kill "$CAP_PID" 2>/dev/null || true
    tmux kill-session -t "$SESSION" 2>/dev/null || true
    docker rm -f "$SESSION" >/dev/null 2>&1 || true
    rm -rf "$WORK"
}
trap cleanup EXIT INT TERM

wait_s() { timeout "$1" tail -f /dev/null || true; }
key() { tmux send-keys -t "$SESSION" "$@"; }
# type text like a person would
typ() {
    rest=$1
    while [ -n "$rest" ]; do
        c=${rest%"${rest#?}"}
        rest=${rest#?}
        if [ "$c" = " " ]; then key Space; else key -l "$c"; fi
        wait_s 0.03
    done
}

tmux new-session -d -s "$SESSION" -x "$COLS" -y "$ROWS" \
    "docker run --rm -it --name $SESSION --hostname demo \
        -e TERM=xterm-256color -e COLORTERM=truecolor -e LANG=C.UTF-8 \
        -e PS1='demo\$ ' \
        -v $BIN:/usr/local/bin/mtop:ro -v $ROOT/scripts/demo:/demo:ro \
        debian:12-slim bash --norc -i"
wait_s 3
key 'source /demo/workload.sh; cd /demo; clear' Enter
wait_s 1.5

# capture frames in the background (timestamped)
(
    i=0
    while tmux has-session -t "$SESSION" 2>/dev/null; do
        f=$(printf '%s/%05d' "$FRAMES" "$i")
        tmux capture-pane -t "$SESSION" -e -p > "$f.txt" 2>/dev/null || break
        date +%s.%N > "$f.t"
        i=$((i + 1))
        wait_s 0.1
    done
) &
CAP_PID=$!

wait_s 0.8
typ 'mtop -d 1'; key Enter
wait_s 3
key t;          wait_s 2.5               # tree view
key Down; wait_s 0.4; key Down; wait_s 0.4; key Down; wait_s 1.2
key /; wait_s 0.5; typ 'enc'; wait_s 0.6; key Enter; wait_s 2   # filter
key Escape;     wait_s 1
key t;          wait_s 0.8
key Enter;      wait_s 3                 # detail of the selected process
key Escape;     wait_s 0.8
key S;          wait_s 2.5               # setup screen
key Escape;     wait_s 0.6
key q;          wait_s 0.8

typ 'mtop -d 1 --layout server'; key Enter
wait_s 4.5
key q; wait_s 0.8

typ "mtop -d 1 --rule 'name:hog rss > 150M for 2s -> term' -- perl hog.pl"
key Enter
wait_s 10
key q; wait_s 1.5

kill "$CAP_PID" 2>/dev/null || true
wait "$CAP_PID" 2>/dev/null || true
CAP_PID=

python3 "$ROOT/scripts/demo/frames2gif.py" "$FRAMES" "$OUT" "$COLS" "$ROWS"
ls -la "$OUT"
