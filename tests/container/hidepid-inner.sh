#!/bin/sh
# Runs inside `docker run --rm ubuntu:24.04`, mounted read-only at /src.
# Builds mtop in /tmp, enters a new PID+mount namespace with a private /proc,
# mounts it with hidepid=2 and checks what an unprivileged user can see.
set -eu

skip() {
    echo "skip hidepid: $*" >&2
    exit 77
}

[ "$(id -u)" -eq 0 ] || skip "not root inside the container"

export DEBIAN_FRONTEND=noninteractive
apt-get update -qq
apt-get install -y -qq gcc make util-linux coreutils procps jq >/dev/null

rm -rf /tmp/mtop
cp -a /src /tmp/mtop
cd /tmp/mtop
make -s clean >/dev/null 2>&1 || true
make -s

useradd -u 1234 -m -s /bin/sh mtopuser

exec unshare --pid --fork --mount-proc sh -c '
set -eu
cd /tmp/mtop

root1=
root2=
usleep=
cleanup() {
    [ -z "$root1" ] || kill "$root1" 2>/dev/null || true
    [ -z "$root2" ] || kill "$root2" 2>/dev/null || true
    [ -z "$usleep" ] || kill "$usleep" 2>/dev/null || true
}
trap cleanup EXIT HUP INT TERM

# Two processes owned by root, and one owned by the unprivileged user.
sleep 600 & root1=$!
sleep 601 & root2=$!
HOME=/tmp XDG_CONFIG_HOME=/tmp/mtopuser-config \
    setpriv --reuid=1234 --regid=1234 --clear-groups sleep 602 & usleep=$!
sleep 0.2

if ! mount -o remount,hidepid=2 /proc 2>/dev/null; then
    mount -t proc -o hidepid=2 proc /proc || {
        echo "skip hidepid: cannot mount /proc with hidepid=2" >&2
        exit 77
    }
fi
if ! grep " /proc " /proc/self/mountinfo | grep -Eq "hidepid=(2|invisible)"; then
    echo "skip hidepid: hidepid=2 is not in the mount options" >&2
    exit 77
fi

fail=0
note() { printf "  %s\n" "$*"; }

echo "== hidepid=2 as uid 1234 =="
HOME=/tmp XDG_CONFIG_HOME=/tmp/mtopuser-config \
    setpriv --reuid=1234 --regid=1234 --clear-groups \
    /tmp/mtop/mtop -b -n 1 >/tmp/batch.txt 2>/tmp/batch.err || fail=1
if [ -s /tmp/batch.err ]; then
    note "stderr: $(cat /tmp/batch.err)"
    fail=1
fi
if grep -q "Note: /proc hidepid" /tmp/batch.txt; then
    note "header note present: $(grep "Note: /proc hidepid" /tmp/batch.txt)"
else
    note "FAIL: the hidepid note is missing"
    fail=1
fi
if grep -Eq "^[[:space:]]*($root1|$root2)[[:space:]]" /tmp/batch.txt; then
    note "FAIL: a root process is visible to uid 1234"
    fail=1
else
    note "root processes $root1 and $root2 are hidden"
fi
if grep -Eq "^[[:space:]]*$usleep[[:space:]]" /tmp/batch.txt; then
    note "own process $usleep is visible"
else
    note "FAIL: own process $usleep is missing"
    fail=1
fi
note "batch rows: $(grep -Ec "^[[:space:]]*[0-9]+[[:space:]]" /tmp/batch.txt)"

echo "== --json as uid 1234 =="
HOME=/tmp XDG_CONFIG_HOME=/tmp/mtopuser-config \
    setpriv --reuid=1234 --regid=1234 --clear-groups \
    /tmp/mtop/mtop -b -n 1 --json >/tmp/out.json 2>/tmp/json.err || fail=1
if [ -s /tmp/json.err ]; then
    note "stderr: $(cat /tmp/json.err)"
    fail=1
fi
if jq -e ".procs | length > 0" /tmp/out.json >/dev/null 2>&1; then
    note "valid JSON with $(jq ".procs | length" /tmp/out.json) processes"
else
    note "FAIL: --json did not produce a valid object"
    fail=1
fi
if grep -Eq "\"pid\":[[:space:]]*($root1|$root2)([^0-9]|$)" /tmp/out.json; then
    note "FAIL: --json includes a hidden root process"
    fail=1
else
    note "hidden root processes are absent from --json"
fi

# hidepid=1 keeps the directories visible but makes stat/status unreadable:
# this is the EACCES path of `mtop -p`.
if mount -o remount,hidepid=1 /proc 2>/dev/null; then
    echo "== -p on a hidepid=1 process as uid 1234 =="
    set +e
    HOME=/tmp XDG_CONFIG_HOME=/tmp/mtopuser-config \
        setpriv --reuid=1234 --regid=1234 --clear-groups \
        /tmp/mtop/mtop -b -n 1 -p "$root1" >/tmp/p.out 2>/tmp/p.err
    prc=$?
    set -e
    if [ "$prc" -eq 2 ] && grep -q "permission denied (is /proc mounted with hidepid?)" /tmp/p.err; then
        note "accurate message and exit 2: $(cat /tmp/p.err)"
    else
        note "FAIL: -p gave rc=$prc, stderr=$(cat /tmp/p.err)"
        fail=1
    fi
else
    note "skip -p EACCES path: cannot remount with hidepid=1"
fi

echo "== batch excerpt =="
sed -n "1,10p" /tmp/batch.txt | sed "s/^/  /"

if [ "$fail" -ne 0 ]; then
    echo "hidepid: FAIL"
    exit 1
fi
echo "hidepid: PASS"
'
