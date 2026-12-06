#!/usr/bin/env bash
# test_deploy.sh - checks the Pi deployment files (deploy/) as far as a
# machine without the Pi's sensors, root, or our systemd unit can.
# Usage: test_deploy.sh SUP_BIN HUB_BIN FAKE_BIN   (run from the repo root)
set -u

SUP=$1
HUB=$2
FAKE=$(cd "$(dirname "$3")" && pwd)/$(basename "$3") # absolute: used from scripts
TMP=$(mktemp -d "${TMPDIR:-/tmp}/rt-dep.XXXXXX") || exit 1
ROOT=$TMP/root
UNIT=deploy/roomtrace.service
SUP_PID=
pass=0
fail=0

cleanup() {
    [ -n "$SUP_PID" ] && kill -9 "$SUP_PID" 2>/dev/null
    pkill -9 -f "$TMP" 2>/dev/null
    rm -rf "$TMP"
}
trap cleanup EXIT

ok() { echo "PASS: $1"; pass=$((pass + 1)); }
bad() { echo "FAIL: $1"; fail=$((fail + 1)); }

# The value of KEY= in the unit (first occurrence), continuation lines joined.
unit_value() {
    sed -e ':a' -e '/\\$/N; s/\\\n//; ta' "$1" | sed -n "s/^$2=//p" | head -n 1
}

# 1. install.sh: shell syntax; bad usage exits 1; --root stages every file
#    with the right modes and warns about sensor programs not built yet.
bash -n deploy/install.sh || bad "install.sh syntax"
if deploy/install.sh --bogus >/dev/null 2>&1 || deploy/install.sh --root >/dev/null 2>&1; then
    bad "install.sh accepts bad usage"
fi
# Stage with this run's binaries (they may be ASan builds; that is fine).
mkdir -p "$TMP/repo/build" "$TMP/repo/deploy"
cp "$SUP" "$TMP/repo/build/supervisor"
cp "$HUB" "$TMP/repo/build/hub"
cp deploy/roomtrace.service deploy/README.md deploy/install.sh "$TMP/repo/deploy/"
warn=$(cd "$TMP/repo" && deploy/install.sh --root "$ROOT" 2>&1 >/dev/null)
st=$?
mode() { stat -c %a "$1" 2>/dev/null; }
if [ "$st" = 0 ] &&
   [ "$(mode "$ROOT/opt/roomtrace/bin/supervisor")" = 755 ] &&
   [ "$(mode "$ROOT/opt/roomtrace/bin/hub")" = 755 ] &&
   [ "$(mode "$ROOT/etc/systemd/system/roomtrace.service")" = 644 ] &&
   [ "$(mode "$ROOT/opt/roomtrace/README.md")" = 644 ] &&
   cmp -s "$UNIT" "$ROOT/etc/systemd/system/roomtrace.service" &&
   [ "$(grep -c 'not built yet' <<<"$warn")" = 2 ]; then
    ok "install.sh --root stages binaries, unit, README; warns about missing sensors"
else
    bad "install.sh --root (exit=$st, warnings: $warn)"
fi
# A real install (not --root) needs root, and says so.
if [ "$(id -u)" != 0 ]; then
    out=$(cd "$TMP/repo" && deploy/install.sh 2>&1)
    if [ $? = 1 ] && grep -q 'run with sudo' <<<"$out" && [ ! -e /opt/roomtrace/bin/hub ]; then
        ok "install.sh without root refuses and installs nothing"
    else
        bad "install.sh without root: $out"
    fi
fi
# Without build/hub it refuses.
rm "$TMP/repo/build/hub"
if (cd "$TMP/repo" && deploy/install.sh --root "$TMP/root2" >/dev/null 2>&1); then
    bad "install.sh ran without build/hub"
else
    ok "install.sh refuses without a build"
fi

# 2. The unit file: systemd-analyze verify finds nothing wrong once its
#    program paths point at the staged files; stop timeout exceeds the
#    supervisor's 5 s grace; restarts forever; no network dependency.
for s in bme280 veml7700; do
    printf '#!/bin/sh\nexit 0\n' >"$ROOT/opt/roomtrace/bin/$s"
    chmod 755 "$ROOT/opt/roomtrace/bin/$s"
done
sed "s#/opt/roomtrace#$ROOT/opt/roomtrace#g" "$UNIT" >"$TMP/roomtrace.service"
if command -v systemd-analyze >/dev/null; then
    out=$(systemd-analyze verify "$TMP/roomtrace.service" 2>&1)
    if [ -z "$out" ]; then
        ok "systemd-analyze verify: no problems"
    else
        bad "systemd-analyze verify: $out"
    fi
else
    echo "SKIP: systemd-analyze not installed"
fi
stop=$(unit_value "$UNIT" TimeoutStopSec)
if [ "$stop" -gt 5 ] 2>/dev/null &&
   [ "$(unit_value "$UNIT" KillMode)" = mixed ] &&
   [ "$(unit_value "$UNIT" Restart)" = always ] &&
   [ "$(unit_value "$UNIT" StartLimitIntervalSec)" = 0 ] &&
   ! grep -qi 'network' <(grep -E '^(After|Wants|Requires)=' "$UNIT"); then
    ok "unit: stop timeout over 5 s grace, KillMode=mixed, restarts forever, no network"
else
    bad "unit settings (TimeoutStopSec=$stop)"
fi

# 3. The unit's own ExecStart, run as systemd would (with paths moved into
#    TMP and stand-ins for the sensor programs): all three children start,
#    both sensors reach the hub, and SIGTERM to the supervisor alone
#    (KillMode=mixed) stops everything cleanly within TimeoutStopSec.
RUN=$TMP/run
STATE=$TMP/state
mkdir -p "$RUN" "$STATE"
cat >"$ROOT/opt/roomtrace/bin/bme280" <<EOF
#!/bin/sh
exec "$FAKE" "$RUN/hub.sock" 1000000 1000
EOF
cat >"$ROOT/opt/roomtrace/bin/veml7700" <<EOF
#!/bin/sh
exec "$FAKE" "$RUN/hub.sock" 1000000 1000 @status
EOF
cmd=$(unit_value "$UNIT" ExecStart |
      sed -e "s#/opt/roomtrace#$ROOT/opt/roomtrace#g" \
          -e "s#/var/lib/roomtrace#$STATE#g" -e "s#/tmp/roomtrace#$RUN#g")
# systemd splits ExecStart on spaces, honoring double quotes, like the shell.
eval "set -- $cmd"
nargs=$#
"$@" >"$TMP/out" 2>&1 &
SUP_PID=$!
for _ in $(seq 1 100); do
    [ "$(grep -c '"msg":{"type":"reading"' "$STATE/roomtrace.log" 2>/dev/null)" -ge 2 ] &&
        grep -q 'hub: status veml7700 ok' "$TMP/out" && break
    sleep 0.1
done
started=$(grep -c '^supervisor: started ' "$TMP/out")
start=$(date +%s%N)
kill -TERM "$SUP_PID"
for _ in $(seq 1 $((stop * 10))); do
    kill -0 "$SUP_PID" 2>/dev/null || break
    sleep 0.1
done
if kill -0 "$SUP_PID" 2>/dev/null; then
    st=timeout
else
    wait "$SUP_PID"
    st=$?
fi
SUP_PID=
took_ms=$(( ($(date +%s%N) - start) / 1000000 ))
if [ "$nargs" = 5 ] && [ "$started" = 3 ] && [ "$st" = 0 ] &&
   grep -q '"msg":{"type":"reading"' "$STATE/roomtrace.log" &&
   grep -q '"msg":{"type":"status","seq":[0-9]*,"sensor":"veml7700"' "$STATE/roomtrace.log" &&
   grep -q 'hub: status veml7700 ok' "$TMP/out" && ! grep -q '"type":"reading"' "$TMP/out" &&
   grep -q 'supervisor: stopped (killed 0)' "$TMP/out" &&
   ! grep -q 'exited with code [1-9]' "$TMP/out" &&
   tail -n 1 "$STATE/roomtrace.log" | grep -q '"event":"hub_stop"' &&
   tail -n 1 "$STATE/supervisor.log" | grep -q '"event":"supervisor_stop"' &&
   [ ! -e "$RUN/hub.sock" ] && ! pgrep -f "$TMP" >/dev/null &&
   [ "$took_ms" -lt $((stop * 1000)) ]; then
    ok "unit ExecStart runs hub and both sensors; SIGTERM stops all in ${took_ms} ms"
else
    bad "unit ExecStart run (args=$nargs started=$started exit=$st took=${took_ms} ms)"
    cat "$TMP/out"
fi

echo "passed=$pass failed=$fail"
[ "$fail" = 0 ]
