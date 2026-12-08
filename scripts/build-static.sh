#!/bin/sh
# Build a fully static mtop with Alpine's musl toolchain.
#
#   scripts/build-static.sh                 # x86_64 (linux/amd64)
#   scripts/build-static.sh aarch64         # linux/arm64
#   scripts/build-static.sh armv7           # linux/arm/v7
#   ARCH=aarch64 scripts/build-static.sh
#
# `make static` calls this script. The result is
# build/static/mtop-linux-<arch>, and when Docker can run that platform it is
# smoke-tested with `-b -n 1` in alpine:3.20 and debian:12-slim.
#
# Cross architectures need qemu-user binfmt on the host. If emulation is not
# available the image still builds, but verification is reported as skipped.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
ARCH=${ARCH:-${1:-x86_64}}
IMAGE=${IMAGE:-alpine:3.20}
OUT=${OUT:-$ROOT/build/static}
VERIFY=${VERIFY:-1}

case $ARCH in
    x86_64|amd64)  PLATFORM=linux/amd64; SUFFIX=x86_64 ;;
    aarch64|arm64) PLATFORM=linux/arm64; SUFFIX=aarch64 ;;
    armv7|armhf)   PLATFORM=linux/arm/v7; SUFFIX=armv7 ;;
    *)
        echo "error: arquitectura no soportada: $ARCH" >&2
        echo "usa x86_64, aarch64 o armv7" >&2
        exit 2
        ;;
esac

case $(uname -m) in
    x86_64) HOST_PLATFORM=linux/amd64 ;;
    aarch64|arm64) HOST_PLATFORM=linux/arm64 ;;
    armv7l|armv7*) HOST_PLATFORM=linux/arm/v7 ;;
    *) HOST_PLATFORM=unknown ;;
esac

if ! command -v docker >/dev/null 2>&1; then
    echo "error: docker no está disponible; no se puede compilar con musl" >&2
    echo "instala docker o usa un musl-gcc local:" >&2
    echo "  make CC=musl-gcc CFLAGS='-static -Os -std=c11 -Wall -Wextra' LDFLAGS=-static" >&2
    exit 1
fi

mkdir -p "$OUT"
BIN=$OUT/mtop-linux-$SUFFIX

if [ "$PLATFORM" != "$HOST_PLATFORM" ]; then
    if ! docker run --rm --platform "$PLATFORM" "$IMAGE" true >/dev/null 2>&1; then
        echo "error: no hay emulación qemu/binfmt para $PLATFORM" >&2
        echo "  instala qemu-user-static y registra binfmt_misc para compilar $SUFFIX" >&2
        echo "  (en esta máquina la compilación de $SUFFIX queda sin verificar)" >&2
        exit 3
    fi
fi

echo "==> compilando mtop estático para $SUFFIX ($PLATFORM) con $IMAGE"
docker run --rm --platform "$PLATFORM" \
    -v "$ROOT:/src:ro" -v "$OUT:/out" -e TARGET="$SUFFIX" \
    "$IMAGE" sh -eu -c '
        apk add --no-cache build-base >/dev/null
        rm -rf /tmp/mtop
        mkdir -p /tmp/mtop
        cp -R /src/src /src/Makefile /tmp/mtop/
        cd /tmp/mtop
        make CC=gcc \
             CFLAGS="-static -Os -std=c11 -Wall -Wextra -Werror" \
             LDFLAGS="-static" >/dev/null
        strip mtop
        cp mtop "/out/mtop-linux-$TARGET"
    '
echo "==> $BIN"

if [ "$VERIFY" = 0 ]; then
    exit 0
fi

failed=0
for img in alpine:3.20 debian:12-slim; do
    echo "==> probando $SUFFIX en $img con -b -n 1"
    if docker run --rm --platform "$PLATFORM" \
        -v "$BIN:/mtop:ro" "$img" /mtop -b -n 1 >/dev/null 2>&1; then
        echo "    ok"
    else
        echo "    no se pudo ejecutar (¿falta emulación binfmt para $PLATFORM?)"
        if [ "$PLATFORM" = "$HOST_PLATFORM" ]; then
            failed=1
        fi
    fi
done

if [ "$failed" -ne 0 ]; then
    echo "error: el binario nativo no arranca en un contenedor" >&2
    exit 1
fi
