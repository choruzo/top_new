#!/bin/sh
# One bounded user service, with no inherited mtoprc rules or journalled rows.
set -eu
if [ "$#" -lt 1 ] || [ "$#" -gt 2 ]; then
    echo "usage: $0 FILE [SAMPLES]" >&2
    exit 2
fi
samples=${2:-450}
case $samples in ''|*[!0-9]*) echo "invalid sample count" >&2; exit 2 ;; esac
if ! [ "$samples" -ge 1 ] || ! [ "$samples" -le 1800 ]; then
    echo "expected 1 to 1800 samples" >&2
    exit 2
fi
root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
case $1 in /*) file=$1 ;; *) file=$PWD/$1 ;; esac
if [ -e "$file" ] || [ -L "$file" ] || [ ! -w "$(dirname -- "$file")" ]; then
    echo "choose a new recording in a writable directory" >&2
    exit 2
fi
exec systemd-run --user --collect --property=StandardOutput=null \
    --property=RuntimeMaxSec=2h --property=Type=exec \
    "$root/mtop" --config /dev/null -b -d 2 -n "$samples" --record "$file"
