#!/bin/sh
# Build and run the libFuzzer harnesses in a throwaway ubuntu:24.04
# container with clang 18. Nothing is installed on the host.
#
#   make fuzz                       FUZZ_TIME=60 per harness
#   make fuzz FUZZ_TIME=600         ten minutes per harness
#   FUZZ_HARNESSES="guard" make fuzz
set -eu

FUZZ_TIME=${FUZZ_TIME:-60}
HARNESSES=${HARNESSES:-${FUZZ_HARNESSES:-guard layout config proc}}
PARALLEL=${PARALLEL:-0}
HOST_UID=$(id -u)
HOST_GID=$(id -g)

if ! command -v docker >/dev/null 2>&1; then
    echo "error: make fuzz needs Docker (the host has no clang/libFuzzer)" >&2
    exit 1
fi

mkdir -p build/fuzz
exec docker run --rm \
    -e FUZZ_TIME="$FUZZ_TIME" \
    -e HARNESSES="$HARNESSES" \
    -e PARALLEL="$PARALLEL" \
    -e HOST_UID="$HOST_UID" \
    -e HOST_GID="$HOST_GID" \
    -v "$PWD:/src" -w /src \
    ubuntu:24.04 sh -c '
        set -eu
        export DEBIAN_FRONTEND=noninteractive
        apt-get update -qq
        apt-get install -y -qq clang-18 make >/dev/null
        exec sh tests/fuzz/in-container.sh
    '
