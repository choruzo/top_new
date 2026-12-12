#!/bin/sh
# Default: package the static artifact (no shared-library dependencies).
# Native override: BINARY=./mtop sh packaging/rpm/build-rpm.sh
# Cross: RPM_ARCH=aarch64 BINARY=build/static/mtop-linux-aarch64 make rpm
set -eu
umask 022
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
cd "$ROOT"
RPM_ARCH=${RPM_ARCH:-$(uname -m)}
case $RPM_ARCH in
    x86_64) machine_expected='Advanced Micro Devices X86-64' ;;
    aarch64) machine_expected='AArch64' ;;
    *) echo "error: arquitectura RPM no soportada: $RPM_ARCH" >&2; exit 2 ;;
esac
BINARY=${BINARY:-build/static/mtop-linux-$RPM_ARCH}
case $BINARY in /*) ;; *) BINARY=$ROOT/$BINARY ;; esac
if [ ! -f "$BINARY" ] && [ "$BINARY" = "$ROOT/build/static/mtop-linux-$RPM_ARCH" ]; then
    ARCH=$RPM_ARCH sh scripts/build-static.sh
fi
[ -x "$BINARY" ] || { echo "error: binario no ejecutable: $BINARY" >&2; exit 1; }
command -v rpmbuild >/dev/null 2>&1 || { echo 'error: rpmbuild es necesario (paquete rpm)' >&2; exit 1; }
# readelf is provided by binutils. Refuse mislabeled packages and non-ELF
# inputs; the check also applies to the cross architectures.
command -v readelf >/dev/null 2>&1 || { echo "error: readelf es necesario (binutils)" >&2; exit 1; }
export LC_ALL=C
machine=$(readelf -h "$BINARY" | sed -n 's/^ *Machine: *//p')
[ "$machine" = "$machine_expected" ] || {
    echo "error: ELF $machine no corresponde a $RPM_ARCH" >&2; exit 1; }
VERSION=$(sh scripts/version.sh | sed 's/-dev/~dev/')
case $VERSION in
    ''|*[!0-9A-Za-z.+~]*) echo "error: versión no válida para RPM: $VERSION" >&2; exit 1 ;;
esac
# Static inputs have no ELF NEEDED entries: turn off dependency generation so
# rpm cannot invent Requires for a foreign-architecture payload. Dynamic
# inputs keep it and get their dependencies calculated as usual.
static=0
if ! readelf -d "$BINARY" 2>/dev/null | grep -q '(NEEDED)'; then
    static=1
fi
OUT=${OUT:-$ROOT/build/dist}
mkdir -p "$OUT"
OUT=$(CDPATH= cd -- "$OUT" && pwd)
topdir=$(mktemp -d)
trap 'rm -rf "$topdir"' EXIT HUP INT TERM
mkdir -p "$topdir/SOURCES" "$topdir/BUILD" "$topdir/RPMS"
install -m755 "$BINARY" "$topdir/SOURCES/mtop"
install -m644 docs/mtop.1 "$topdir/SOURCES/mtop.1"
install -m644 LICENSE "$topdir/SOURCES/LICENSE"
install -m644 README.md "$topdir/SOURCES/README.md"
cp packaging/rpm/mtop.spec "$topdir/mtop.spec"
set -- --target "$RPM_ARCH" \
    --define "_topdir $topdir" \
    --define "_sourcedir $topdir/SOURCES" \
    --define "_builddir $topdir/BUILD" \
    --define "_rpmdir $topdir/RPMS" \
    --define "mtop_version $VERSION"
[ "$static" = 0 ] || set -- "$@" --define "mtop_static 1"
rpmbuild -bb "$@" "$topdir/mtop.spec"
built=$topdir/RPMS/$RPM_ARCH/mtop-$VERSION-1.$RPM_ARCH.rpm
[ -f "$built" ] || { echo "error: rpmbuild no generó $built" >&2; exit 1; }
install -m644 "$built" "$OUT/"
