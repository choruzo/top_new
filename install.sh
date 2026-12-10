#!/bin/sh
# Install mtop from the GitHub releases (static binary, no dependencies).
#
#   curl -fsSL https://raw.githubusercontent.com/choruzo/top_new/main/install.sh | sh
#   wget -qO- https://raw.githubusercontent.com/choruzo/top_new/main/install.sh | sh
#
# Options (environment variables):
#   MTOP_VERSION=v1.0   install that release instead of the latest one
#   PREFIX=/usr/local   install there (default: ~/.local, or /usr/local as root)
#   UNINSTALL=1         remove the binary and the man page instead
#
# The binary goes to $PREFIX/bin/mtop and the man page to
# $PREFIX/share/man/man1/mtop.1. The download is checked against the
# release's SHA256SUMS before anything is installed.
set -eu

REPO=choruzo/top_new

say() { printf '%s\n' "mtop-install: $*" >&2; }
die() { say "error: $*"; exit 1; }

if [ -z "${PREFIX:-}" ]; then
    if [ "$(id -u)" = 0 ]; then PREFIX=/usr/local; else PREFIX=$HOME/.local; fi
fi
BINDIR=$PREFIX/bin
MANDIR=$PREFIX/share/man/man1

if [ "${UNINSTALL:-0}" = 1 ]; then
    rm -f "$BINDIR/mtop" "$MANDIR/mtop.1"
    say "removed $BINDIR/mtop and $MANDIR/mtop.1"
    exit 0
fi

[ "$(uname -s)" = Linux ] || die "mtop only runs on Linux"

case $(uname -m) in
    x86_64|amd64)           ARCH=x86_64 ;;
    aarch64|arm64)          ARCH=aarch64 ;;
    armv7l|armv7*|armv8l)   ARCH=armv7 ;;
    *) die "no prebuilt binary for $(uname -m); build from source: git clone https://github.com/$REPO && cd top_new && make && make install" ;;
esac

if command -v curl >/dev/null 2>&1; then
    fetch() { curl -fsSL --retry 2 -o "$2" "$1"; }
elif command -v wget >/dev/null 2>&1; then
    fetch() { wget -q -O "$2" "$1"; }
else
    die "curl or wget is needed"
fi

if command -v sha256sum >/dev/null 2>&1; then
    sha() { sha256sum "$1" | cut -d' ' -f1; }
elif command -v shasum >/dev/null 2>&1; then
    sha() { shasum -a 256 "$1" | cut -d' ' -f1; }
else
    die "sha256sum is needed to verify the download"
fi

VERSION=${MTOP_VERSION:-latest}
if [ "$VERSION" = latest ]; then
    BASE=https://github.com/$REPO/releases/latest/download
else
    BASE=https://github.com/$REPO/releases/download/$VERSION
fi

TMP=$(mktemp -d 2>/dev/null || mktemp -d -t mtop)
trap 'rm -rf "$TMP"' EXIT INT TERM

FILE=mtop-linux-$ARCH
say "downloading $FILE ($VERSION)"
fetch "$BASE/$FILE" "$TMP/mtop" || die "download failed: $BASE/$FILE"
fetch "$BASE/SHA256SUMS" "$TMP/SHA256SUMS" || die "download failed: $BASE/SHA256SUMS"

want=$(awk -v f="$FILE" '$2 == f || $2 == "*" f { print $1 }' "$TMP/SHA256SUMS")
[ -n "$want" ] || die "$FILE is not listed in SHA256SUMS"
[ "$(sha "$TMP/mtop")" = "$want" ] || die "checksum mismatch for $FILE"
chmod 755 "$TMP/mtop"
"$TMP/mtop" --version >/dev/null 2>&1 || die "the downloaded binary does not run here"
TAG=$("$TMP/mtop" --version | awk '{print "v" $2}')

mkdir -p "$BINDIR" || die "cannot create $BINDIR (try PREFIX=... or run as root)"
cp "$TMP/mtop" "$BINDIR/mtop.new" && mv -f "$BINDIR/mtop.new" "$BINDIR/mtop" \
    || die "cannot write $BINDIR/mtop"
say "installed $BINDIR/mtop ($("$BINDIR/mtop" --version))"

# The man page is not a release asset: take it from the same tag.
if fetch "https://raw.githubusercontent.com/$REPO/$TAG/docs/mtop.1" "$TMP/mtop.1" 2>/dev/null; then
    if mkdir -p "$MANDIR" 2>/dev/null && cp "$TMP/mtop.1" "$MANDIR/mtop.1" 2>/dev/null; then
        say "installed $MANDIR/mtop.1"
    fi
fi

case ":$PATH:" in
    *":$BINDIR:"*) say "run: mtop" ;;
    *) say "$BINDIR is not in your PATH; add this to your shell profile:"
       say "  export PATH=\"$BINDIR:\$PATH\"" ;;
esac
