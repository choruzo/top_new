#!/bin/sh
# Build from the tracked working tree, including local tracked modifications.
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"
VERSION=$(sh scripts/version.sh)
case $VERSION in ''|*[!0-9A-Za-z.+~-]*) echo 'error: versión no válida' >&2; exit 1 ;; esac
OUT=$ROOT/build/dist
mkdir -p "$OUT"
for arch in x86_64 aarch64 armv7; do
    ARCH=$arch OUT=$OUT sh scripts/build-static.sh
done
# git's file list excludes build outputs and preserves fixture dotfiles.
git ls-files -z | tar --null -T - --transform "s,^,mtop-$VERSION/," \
    -czf "$OUT/mtop-$VERSION.tar.gz"
cd "$OUT"
sha256sum mtop-linux-* "mtop-$VERSION.tar.gz" >SHA256SUMS
cat SHA256SUMS
