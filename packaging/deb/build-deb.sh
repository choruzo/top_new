#!/bin/sh
# Default: package the static artifact (no shared-library dependencies).
# Native override: BINARY=./mtop sh packaging/deb/build-deb.sh
# Cross: DEB_ARCH=arm64 BINARY=build/static/mtop-linux-aarch64 make deb
set -eu
umask 022
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
cd "$ROOT"
DEB_ARCH=${DEB_ARCH:-$(dpkg --print-architecture)}
case $DEB_ARCH in
    amd64) arch=x86_64 ;;
    arm64) arch=aarch64 ;;
    armhf) arch=armv7 ;;
    *) echo "error: arquitectura Debian no soportada: $DEB_ARCH" >&2; exit 2 ;;
esac
BINARY=${BINARY:-build/static/mtop-linux-$arch}
case $BINARY in /*) ;; *) BINARY=$ROOT/$BINARY ;; esac
if [ ! -f "$BINARY" ] && [ "$BINARY" = "$ROOT/build/static/mtop-linux-$arch" ]; then
    ARCH=$arch sh scripts/build-static.sh
fi
[ -x "$BINARY" ] || { echo "error: binario no ejecutable: $BINARY" >&2; exit 1; }
VERSION=$(sh scripts/version.sh | sed 's/-dev/~dev/')
OUT=${OUT:-$ROOT/build/dist}
mkdir -p "$OUT"
OUT=$(CDPATH= cd -- "$OUT" && pwd)
stage=$(mktemp -d)
trap 'rm -rf "$stage"' EXIT HUP INT TERM
install -Dm755 "$BINARY" "$stage/usr/bin/mtop"
install -d "$stage/usr/share/man/man1" "$stage/DEBIAN"
gzip -n -9 -c docs/mtop.1 >"$stage/usr/share/man/man1/mtop.1.gz"
install -Dm644 packaging/deb/copyright "$stage/usr/share/doc/mtop/copyright"
install -Dm644 LICENSE "$stage/usr/share/doc/mtop/LICENSE"
# readelf is provided by binutils. Determine dependencies only for dynamic
# inputs; never claim an arbitrary native executable is dependency-free.
command -v readelf >/dev/null 2>&1 || { echo "error: readelf es necesario (binutils)" >&2; exit 1; }
# Refuse mislabeled packages and non-ELF inputs.
export LC_ALL=C
machine=$(readelf -h "$BINARY" | sed -n 's/^ *Machine: *//p')
case "$DEB_ARCH:$machine" in
    'amd64:Advanced Micro Devices X86-64'|'arm64:AArch64'|'armhf:ARM') ;;
    *) echo "error: ELF $machine no corresponde a $DEB_ARCH" >&2; exit 1 ;;
esac
deps=
if readelf -d "$BINARY" 2>/dev/null | grep -q '(NEEDED)'; then
    mkdir "$stage/debian"
    printf 'Source: mtop\nSection: utils\nPriority: optional\nMaintainer: mtop contributors <noreply@github.com>\n\nPackage: mtop\nArchitecture: any\nDescription: Linux process monitor\n' >"$stage/debian/control"
    deps=$(cd "$stage"; dpkg-shlibdeps -O -e"$stage/usr/bin/mtop" | sed -n 's/^shlibs:Depends=//p')
    [ -n "$deps" ] || { echo 'error: no se resolvieron las dependencias' >&2; exit 1; }
    rm -rf "$stage/debian"
fi
cat >"$stage/DEBIAN/control" <<CONTROL
Package: mtop
Version: $VERSION
Section: utils
Priority: optional
Architecture: $DEB_ARCH
Maintainer: mtop contributors <noreply@github.com>
Homepage: https://github.com/choruzo/top_new
Installed-Size: $(du -sk "$stage/usr" | cut -f1)
Description: configurable Linux process monitor and bounded process guard
 A small C11 terminal monitor reading procfs and sysfs directly, with
 configurable panels, process detail, JSON/CSV output and resource rules.
CONTROL
# Debian represents no dependencies by omitting the Depends field.
[ -z "$deps" ] || printf 'Depends: %s\n' "$deps" >>"$stage/DEBIAN/control"
dpkg-deb --root-owner-group --build "$stage" "$OUT/mtop_${VERSION}_${DEB_ARCH}.deb"
