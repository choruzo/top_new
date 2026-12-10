#!/bin/sh
# Native Alpine container + Zig cross compiler: no host binfmt registration.
# Usage: scripts/build-static.sh [x86_64|aarch64|armv7]
# Also: ARCH=aarch64 make static; OUT=/absolute/path VERIFY=0 make static
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
ARCH=${ARCH:-${1:-x86_64}}
IMAGE=${IMAGE:-alpine:3.20}
OUT=${OUT:-$ROOT/build/static}
VERIFY=${VERIFY:-1}
case $ARCH in
    x86_64|amd64)  SUFFIX=x86_64; TARGET=x86_64-linux-musl; CPU=baseline ;;
    aarch64|arm64) SUFFIX=aarch64; TARGET=aarch64-linux-musl; CPU=baseline ;;
    armv7|armhf)   SUFFIX=armv7; TARGET=arm-linux-musleabihf; CPU=generic+v7a ;;
    *) echo "error: usa x86_64, aarch64 o armv7: $ARCH" >&2; exit 2 ;;
esac
command -v docker >/dev/null 2>&1 || {
    echo 'error: docker es necesario para la compilación estática cruzada' >&2
    exit 1
}
mkdir -p "$OUT"
OUT=$(CDPATH= cd -- "$OUT" && pwd)
BIN=$OUT/mtop-linux-$SUFFIX
echo "==> compilando $SUFFIX con Zig/musl en $IMAGE (sin binfmt)"
docker run --rm -v "$ROOT:/src:ro" -v "$OUT:/out" \
    -e TARGET="$TARGET" -e CPU="$CPU" -e SUFFIX="$SUFFIX" \
    -e LOCAL_UID="$(id -u)" -e LOCAL_GID="$(id -g)" "$IMAGE" sh -eu -c '
        apk add --no-cache zig make >/dev/null
        mkdir /tmp/mtop
        cp -R /src/src /src/Makefile /tmp/mtop/
        cd /tmp/mtop
        make -j2 CC="zig cc -target $TARGET -mcpu=$CPU" \
            CFLAGS="-Os -Wall -Wextra -Werror -std=c11" LDFLAGS="-static -s" >/dev/null
        cp mtop "/out/mtop-linux-$SUFFIX"
        chmod 755 "/out/mtop-linux-$SUFFIX"
        chown "$LOCAL_UID:$LOCAL_GID" "/out/mtop-linux-$SUFFIX"
    '
wc -c "$BIN"
[ "$VERIFY" != 0 ] || exit 0
# Explicit user-mode emulators run on the container's native architecture;
# they never need host kernel/binfmt changes or a foreign Docker platform.
echo "==> comprobando $SUFFIX con -b -n 1 en Alpine"
docker run --rm -v "$BIN:/out/mtop:ro" -e SUFFIX="$SUFFIX" "$IMAGE" sh -eu -c '
    case $SUFFIX in
        x86_64) apk add --no-cache qemu-x86_64 >/dev/null; runner=qemu-x86_64 ;;
        aarch64) apk add --no-cache qemu-aarch64 >/dev/null; runner=qemu-aarch64 ;;
        armv7) apk add --no-cache qemu-arm >/dev/null; runner=qemu-arm ;;
    esac
    "$runner" /out/mtop -b -n 1 >/dev/null
'
# Also exercise the native x86_64 artifact directly on glibc.
if [ "$SUFFIX" = x86_64 ] && [ "$(uname -m)" = x86_64 ]; then
    echo '==> comprobando x86_64 en Debian 12'
    docker run --rm -v "$BIN:/mtop:ro" debian:12-slim /mtop -b -n 1 >/dev/null
fi
echo "ok   $BIN"
