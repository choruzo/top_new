#!/bin/sh
# Real hidepid test in a throwaway container. Nothing is mounted on the host:
# the whole test runs under `docker run --rm` with its own PID and mount
# namespaces and a private /proc.
#
#   tests/container/hidepid.sh
#
# Skips with a clear message when Docker or the required capability is
# unavailable. Not part of `make test` (it needs Docker and network access to
# install the compiler inside ubuntu:24.04). See docs/fuzzing.md.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)

if ! command -v docker >/dev/null 2>&1; then
    echo "skip hidepid: Docker is not installed" >&2
    exit 0
fi

if ! docker info >/dev/null 2>&1; then
    echo "skip hidepid: Docker daemon is not available" >&2
    exit 0
fi

set +e
docker run --rm \
    --cap-add SYS_ADMIN \
    --security-opt apparmor=unconfined \
    --security-opt seccomp=unconfined \
    -v "$ROOT:/src:ro" \
    ubuntu:24.04 sh /src/tests/container/hidepid-inner.sh
rc=$?
set -e

if [ "$rc" -eq 77 ]; then
    echo "skip hidepid: the container cannot create a private /proc" >&2
    exit 0
fi
exit "$rc"
