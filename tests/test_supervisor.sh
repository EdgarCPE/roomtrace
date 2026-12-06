#!/usr/bin/env bash
# test_supervisor.sh - end-to-end checks for the supervisor, with the real hub
# and fake sensors as children.
# Usage: test_supervisor.sh SUP_BIN HUB_BIN FAKE_BIN
# Optional: SUP_WRAP="valgrind ..." runs the supervisor under a wrapper.
set -u

SUP=$1
HUB=$2
FAKE=$3
WRAP=${SUP_WRAP:-}
TMP=$(mktemp -d "${TMPDIR:-/tmp}/rt-sup.XXXXXX") || exit 1
SOCK=$TMP/hub.sock
HUBLOG=$TMP/roomtrace.log
SUPLOG=$TMP/supervisor.log
OUT=$TMP/sup.out
SUP_PID=
SUP_STATUS=
pass=0
fail=0

# Tenths of a second to wait for an event; valgrind is slow.
LIMIT=50
[ -n "$WRAP" ] && LIMIT=200

# Children used below. Commands are split on spaces, so TMP has none.
HUB_CHILD="hub=$HUB $SOCK $HUBLOG"
SENSOR_CHILD="bme280=$FAKE $SOCK 1000000 1000" # one reading a second
CRASH_CHILD="crasher=$FAKE"                     # usage error: exits 1 at once
GHOST_CHILD="ghost=$TMP/no-such-binary"         # exec fails: exits 127

cleanup() {
    [ -n "$SUP_PID" ] && kill -9 "$SUP_PID" 2>/dev/null
    # Anything still running with our socket path in its command line.
    pkill -9 -f "$TMP" 2>/dev/null
    rm -rf "$TMP"
}
trap cleanup EXIT

ok() { echo "PASS: $1"; pass=$((pass + 1)); }
bad() {
    echo "FAIL: $1"
    fail=$((fail + 1))
    echo "--- supervisor output ---"
    cat "$OUT" 2>/dev/null
    echo "-------------------------"
}

# Wait until OUT has at least N lines matching PATTERN (limit in tenths).
wait_for() {
    local limit=${3:-$LIMIT}
    for _ in $(seq 1 "$limit"); do
        [ "$(grep -c -- "$1" "$OUT" 2>/dev/null)" -ge "$2" ] && return 0
        sleep 0.1
    done
    return 1
}

# Start the supervisor with the given children; wait for N "started" lines.
start_sup() {
    local n=$1
    shift
    rm -f "$OUT"
    $WRAP "$SUP" "$SUPLOG" "$@" >"$OUT" 2>&1 &
    SUP_PID=$!
    wait_for 'supervisor: started ' "$n"
}

# PID of the latest start of child NAME.
pid_of() {
    sed -n "s/^supervisor: started $1 (pid \([0-9]*\))\$/\1/p" "$OUT" | tail -n 1
}

alive() { kill -0 "$1" 2>/dev/null; }

# SIGTERM the supervisor and wait (shutdown grace is 5 s); sets SUP_STATUS.
stop_sup() {
    kill -TERM "$SUP_PID"
    for _ in $(seq 1 $((LIMIT + 100))); do
        alive "$SUP_PID" || break
        sleep 0.1
    done
    if alive "$SUP_PID"; then
        kill -9 "$SUP_PID"
        wait "$SUP_PID" 2>/dev/null
        SUP_STATUS=timeout
    else
        wait "$SUP_PID"
        SUP_STATUS=$?
    fi
    SUP_PID=
}

# Field 5 onward of each log record is the JSON payload; print the events.
events() { sed -n 's/.*"event":"\([a-z_]*\)".*/\1/p' "$1" | tr '\n' ' '; }

# 1. Starts every child, and the pipeline runs: the hub receives readings.
if start_sup 2 "$HUB_CHILD" "$SENSOR_CHILD"; then
    HUB1=$(pid_of hub)
    BME1=$(pid_of bme280)
    if alive "$HUB1" && alive "$BME1" && wait_for 'hub: recv' 2; then
        ok "starts all children; hub receives sensor readings"
    else
        bad "start children (hub=$HUB1 bme280=$BME1)"
    fi

    # 2. kill -9 of a sensor: exit noticed, restarted after 1 s, and the hub
    #    sees the sensor's seq start again.
    kill -9 "$BME1"
    if wait_for "supervisor: bme280 (pid $BME1) was killed by signal 9" 1 &&
       wait_for 'supervisor: restarting bme280 in 1000 ms' 1 &&
       wait_for 'supervisor: started bme280 ' 2; then
        BME2=$(pid_of bme280)
        if [ "$BME2" != "$BME1" ] && alive "$BME2" && ! alive "$BME1" &&
           wait_for 'hub: bme280 seq reset to 0' 1; then
            ok "killed sensor restarted; hub sees its restart"
        else
            bad "sensor restart (old=$BME1 new=$BME2)"
        fi
    else
        bad "sensor kill -9 not handled"
    fi

    # 3. kill -9 of the hub: restarted, its log recovered, readings resume.
    recv_before=$(grep -c 'hub: recv' "$OUT")
    kill -9 "$HUB1"
    if wait_for "supervisor: hub (pid $HUB1) was killed by signal 9" 1 &&
       wait_for 'supervisor: started hub ' 2 &&
       wait_for 'hub: recv' $((recv_before + 2)); then
        HUB2=$(pid_of hub)
        if [ "$HUB2" != "$HUB1" ] && alive "$HUB2" &&
           [ "$(grep -c "^hub: log $HUBLOG: " "$OUT")" = 2 ]; then
            ok "killed hub restarted; readings resume"
        else
            bad "hub restart (old=$HUB1 new=$HUB2)"
        fi
    else
        bad "hub kill -9 not handled"
    fi

    # 4. SIGTERM: every child stops (hub cleanly), supervisor exits 0, and
    #    nothing is left running.
    HUB2=$(pid_of hub)
    BME2=$(pid_of bme280)
    stop_sup
    sleep 0.2
    if [ "$SUP_STATUS" = 0 ] && ! alive "$HUB2" && ! alive "$BME2" &&
       ! pgrep -f "$TMP" >/dev/null &&
       grep -q "supervisor: hub (pid $HUB2) exited with code 0" "$OUT" &&
       grep -q 'supervisor: stopped (killed 0)' "$OUT" &&
       [ ! -e "$SOCK" ] && tail -n 1 "$HUBLOG" | grep -q '"event":"hub_stop"' &&
       [ "$(events "$SUPLOG")" = "supervisor_start child_start child_start child_exit restart_scheduled child_start child_exit restart_scheduled child_start stopping child_exit child_exit supervisor_stop " ]; then
        ok "SIGTERM stops all children cleanly; nothing left running"
    else
        bad "SIGTERM shutdown (exit=$SUP_STATUS, events: $(events "$SUPLOG"))"
    fi
else
    bad "supervisor did not start its children"
fi

# 5. A child that keeps failing (exit 1, or exec failure 127) is restarted
#    with growing delays: 1000, 2000, 4000 ms. SIGTERM while children are
#    waiting to restart exits promptly.
rm -f "$SUPLOG"
if start_sup 2 "$CRASH_CHILD" "$GHOST_CHILD" &&
   wait_for 'supervisor: restarting crasher in 4000 ms' 1 &&
   wait_for 'supervisor: restarting ghost in 4000 ms' 1; then
    delays=$(sed -n 's/^supervisor: restarting crasher in \([0-9]*\) ms$/\1/p' "$OUT" | tr '\n' ' ')
    start=$(date +%s%N)
    stop_sup
    took_ms=$(( ($(date +%s%N) - start) / 1000000 ))
    if [ "$delays" = "1000 2000 4000 " ] &&
       grep -q 'supervisor: crasher (pid [0-9]*) exited with code 1' "$OUT" &&
       grep -q 'supervisor: ghost (pid [0-9]*) exited with code 127' "$OUT" &&
       grep -q 'supervisor: cannot run ghost' "$OUT" &&
       [ "$SUP_STATUS" = 0 ] && [ "$took_ms" -lt 3000 ]; then
        ok "crashing child restarted with backoff 1, 2, 4 s; prompt stop"
    else
        bad "backoff (delays: $delays, exit=$SUP_STATUS, stop took ${took_ms} ms)"
    fi
else
    bad "crash-loop children not restarted with backoff"
    [ -n "$SUP_PID" ] && stop_sup
fi

# 6. A child that ignores SIGTERM is killed after the 5 s grace period.
cat >"$TMP/stubborn.sh" <<EOF
trap '' TERM
touch "$TMP/stubborn.ready"
while :; do sleep 0.2; done
EOF
rm -f "$SUPLOG"
if start_sup 1 "stubborn=/bin/bash $TMP/stubborn.sh"; then
    for _ in $(seq 1 "$LIMIT"); do [ -e "$TMP/stubborn.ready" ] && break; sleep 0.1; done
    STUB=$(pid_of stubborn)
    start=$(date +%s%N)
    stop_sup
    took_ms=$(( ($(date +%s%N) - start) / 1000000 ))
    if [ "$SUP_STATUS" = 0 ] && ! alive "$STUB" && [ "$took_ms" -ge 5000 ] &&
       grep -q 'supervisor: killing stubborn (pid [0-9]*): still running after 5000 ms' "$OUT" &&
       grep -q "supervisor: stubborn (pid $STUB) was killed by signal 9" "$OUT" &&
       grep -q 'supervisor: stopped (killed 1)' "$OUT" &&
       grep -q '"event":"child_kill","child":"stubborn"' "$SUPLOG"; then
        ok "child ignoring SIGTERM killed after 5 s grace"
    else
        bad "stubborn child (exit=$SUP_STATUS, took ${took_ms} ms)"
    fi
else
    bad "stubborn child did not start"
fi

# 7. kill -9 of the supervisor: its children get SIGTERM (PR_SET_PDEATHSIG)
#    and stop, the hub cleanly. No orphans.
rm -f "$SUPLOG"
if start_sup 2 "$HUB_CHILD" "$SENSOR_CHILD"; then
    HUB1=$(pid_of hub)
    BME1=$(pid_of bme280)
    kill -9 "$SUP_PID"
    wait "$SUP_PID" 2>/dev/null
    SUP_PID=
    for _ in $(seq 1 "$LIMIT"); do
        alive "$HUB1" || alive "$BME1" || break
        sleep 0.1
    done
    if ! alive "$HUB1" && ! alive "$BME1" && ! pgrep -f "$TMP" >/dev/null &&
       [ ! -e "$SOCK" ] && tail -n 1 "$HUBLOG" | grep -q '"event":"hub_stop"'; then
        ok "children stop when the supervisor is killed; no orphans"
    else
        bad "orphans after supervisor kill -9"
    fi
else
    bad "supervisor did not start its children"
fi

# 8. Bad arguments and an unusable log path exit 1 without starting anything.
args_ok=1
X=$TMP/x.log
for args in "" "$X" "$X Bad=/bin/true" "$X =/bin/true" "$X a=" \
            "$X a=/bin/true a=/bin/true" "$X noequals"; do
    # shellcheck disable=SC2086 # split on purpose
    $WRAP "$SUP" $args >"$OUT" 2>&1
    st=$?
    if [ "$st" != 1 ] || grep -q 'supervisor: started' "$OUT"; then
        args_ok=0
        echo "bad args \"$args\": exit $st"
    fi
done
$WRAP "$SUP" "$TMP/no/such/dir/sup.log" "a=/bin/true" >"$OUT" 2>&1
st=$?
if [ "$args_ok" = 1 ] && [ "$st" = 1 ] && grep -q 'log: cannot open' "$OUT" &&
   ! grep -q 'supervisor: started' "$OUT"; then
    ok "bad arguments and bad log path: exit 1, nothing started"
else
    bad "bad arguments (log path exit=$st)"
fi

echo "passed=$pass failed=$fail"
[ "$fail" = 0 ]
