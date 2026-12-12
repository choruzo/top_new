#!/bin/sh
# Run one or more libFuzzer harnesses inside the container.
# Environment: FUZZ_TIME (seconds per harness, default 60), HARNESSES,
# PARALLEL=1 runs them at the same time.
set -eu

TIME=${FUZZ_TIME:-60}
HARNESSES=${HARNESSES:-guard layout config proc}
PARALLEL=${PARALLEL:-0}
OUT=build/fuzz
ART=$OUT/artifacts
LOGS=$OUT/logs

mkdir -p "$OUT" "$ART" "$LOGS"

if [ "${FUZZ_NO_BUILD:-0}" != 1 ]; then
    make -f tests/fuzz/Makefile
fi

for h in $HARNESSES; do
    mkdir -p "$ART/$h" "$LOGS"
    rm -rf "/tmp/corpus/$h"
    mkdir -p "/tmp/corpus/$h"
    cp -R "tests/fuzz/corpus/$h/." "/tmp/corpus/$h/" 2>/dev/null || true
done

run_one() {
    h=$1
    "$OUT/fuzz_$h" -max_total_time="$TIME" -print_final_stats=1 \
        -artifact_prefix="/tmp/artifacts/$h/" "/tmp/corpus/$h" \
        >"$LOGS/$h.log" 2>&1
}

mkdir -p /tmp/artifacts
for h in $HARNESSES; do mkdir -p "/tmp/artifacts/$h"; done

rc=0
if [ "$PARALLEL" = 1 ]; then
    for h in $HARNESSES; do
        ( if run_one "$h"; then echo 0 >"/tmp/rc.$h"; else echo $? >"/tmp/rc.$h"; fi ) &
    done
    wait || true
else
    for h in $HARNESSES; do
        if run_one "$h"; then echo 0 >"/tmp/rc.$h"; else echo $? >"/tmp/rc.$h"; fi
    done
fi

for h in $HARNESSES; do
    cp -R "/tmp/artifacts/$h/." "$ART/$h/" 2>/dev/null || true
    echo "===== $h (exit $(cat "/tmp/rc.$h" 2>/dev/null || echo '?')) ====="
    tail -n 12 "$LOGS/$h.log" || true
    if [ "$(cat "/tmp/rc.$h" 2>/dev/null || echo 1)" != 0 ]; then
        rc=1
        echo "CRASH/HANG artifacts for $h are in $ART/$h"
    fi
done

if [ -n "${HOST_UID:-}" ] && [ -n "${HOST_GID:-}" ]; then
    chown -R "$HOST_UID:$HOST_GID" "$OUT" 2>/dev/null || true
fi

exit $rc
