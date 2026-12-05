#!/usr/bin/env bash
# test_hub.sh - end-to-end checks for the hub, driven by fake_sensor.
# Usage: test_hub.sh HUB_BIN FAKE_BIN
# Optional: HUB_WRAP="valgrind ..." runs the hub under a wrapper.
set -u

HUB=$1
FAKE=$2
WRAP=${HUB_WRAP:-}
TMP=$(mktemp -d "${TMPDIR:-/tmp}/rt-test.XXXXXX") || exit 1
SOCK=$TMP/hub.sock
OUT=$TMP/hub.out
HUB_PID=
HUB_STATUS=
pass=0
fail=0

# Valgrind is slow, so allow it more time (values are tenths of a second).
LIMIT=30
[ -n "$WRAP" ] && LIMIT=200

cleanup() {
    [ -n "$HUB_PID" ] && kill -9 "$HUB_PID" 2>/dev/null
    rm -rf "$TMP"
}
trap cleanup EXIT

ok() { echo "PASS: $1"; pass=$((pass + 1)); }
bad() {
    echo "FAIL: $1"
    fail=$((fail + 1))
    echo "--- hub output ---"
    cat "$OUT" 2>/dev/null
    echo "------------------"
}

# Start a hub on $SOCK; returns once it reports it is listening.
start_hub() {
    rm -f "$OUT"
    $WRAP "$HUB" "$SOCK" >"$OUT" 2>&1 &
    HUB_PID=$!
    for _ in $(seq 1 "$LIMIT"); do
        grep -q 'hub: listening' "$OUT" 2>/dev/null && return 0
        sleep 0.1
    done
    return 1
}

# Wait until the hub output has at least N lines matching PATTERN.
wait_for() {
    for _ in $(seq 1 "$LIMIT"); do
        [ "$(grep -c "$1" "$OUT" 2>/dev/null)" -ge "$2" ] && return 0
        sleep 0.1
    done
    return 1
}

# SIGTERM the hub and wait for it; sets HUB_STATUS (exit code or "timeout").
stop_hub() {
    kill -TERM "$HUB_PID"
    for _ in $(seq 1 "$LIMIT"); do
        kill -0 "$HUB_PID" 2>/dev/null || break
        sleep 0.1
    done
    if kill -0 "$HUB_PID" 2>/dev/null; then
        kill -9 "$HUB_PID"
        wait "$HUB_PID" 2>/dev/null
        HUB_STATUS=timeout
    else
        wait "$HUB_PID"
        HUB_STATUS=$?
    fi
    HUB_PID=
}

# 1. 100 valid messages all arrive.
if start_hub; then
    "$FAKE" "$SOCK" 100 0 >/dev/null
    wait_for 'hub: recv' 100
    stop_hub
    if grep -q 'received=100 rejected=0' "$OUT" && [ "$HUB_STATUS" = 0 ]; then
        ok "100 valid messages received"
    else
        bad "100 valid messages received (exit=$HUB_STATUS)"
    fi
else
    bad "hub did not start"
fi

# 2. Oversized datagram is rejected; hub keeps running.
BIG=$(printf 'x%.0s' $(seq 1 300))
if start_hub; then
    "$FAKE" "$SOCK" 1 0 "$BIG" >/dev/null
    "$FAKE" "$SOCK" 1 0 >/dev/null
    wait_for 'hub: recv' 1
    stop_hub
    if grep -q 'reject oversized datagram (300 bytes)' "$OUT" &&
       grep -q 'received=1 rejected=1' "$OUT" && [ "$HUB_STATUS" = 0 ]; then
        ok "oversized datagram rejected, hub keeps running"
    else
        bad "oversized datagram rejected (exit=$HUB_STATUS)"
    fi
else
    bad "hub did not start"
fi

# 3. Empty datagram is rejected; hub keeps running.
if start_hub; then
    "$FAKE" "$SOCK" 1 0 "" >/dev/null
    "$FAKE" "$SOCK" 1 0 >/dev/null
    wait_for 'hub: recv' 1
    stop_hub
    if grep -q 'reject empty datagram' "$OUT" &&
       grep -q 'received=1 rejected=1' "$OUT" && [ "$HUB_STATUS" = 0 ]; then
        ok "empty datagram rejected, hub keeps running"
    else
        bad "empty datagram rejected (exit=$HUB_STATUS)"
    fi
else
    bad "hub did not start"
fi

# 4. SIGTERM: exit 0 promptly and remove the socket file.
if start_hub; then
    stop_hub
    if [ "$HUB_STATUS" = 0 ] && [ ! -e "$SOCK" ]; then
        ok "SIGTERM: clean exit, socket removed"
    else
        bad "SIGTERM: clean exit, socket removed (exit=$HUB_STATUS)"
    fi
else
    bad "hub did not start"
fi

# 5. After kill -9 leaves a stale socket file, a new hub still starts.
if start_hub; then
    kill -9 "$HUB_PID"
    wait "$HUB_PID" 2>/dev/null
    HUB_PID=
    if [ -S "$SOCK" ] && start_hub; then
        "$FAKE" "$SOCK" 1 0 >/dev/null
        wait_for 'hub: recv' 1
        stop_hub
        if grep -q 'received=1 rejected=0' "$OUT" && [ "$HUB_STATUS" = 0 ]; then
            ok "restart after kill -9 with stale socket"
        else
            bad "restart after kill -9 with stale socket (exit=$HUB_STATUS)"
        fi
    else
        bad "restart after kill -9: no stale socket or hub did not restart"
    fi
else
    bad "hub did not start"
fi

# 6. Sensor with no hub running: counts failures, does not crash.
rm -f "$SOCK"
FAKE_OUT=$("$FAKE" "$SOCK" 3 0 2>/dev/null)
FAKE_STATUS=$?
if [ "$FAKE_STATUS" = 0 ] && [ "$FAKE_OUT" = "fake_sensor: sent=0 failed=3" ]; then
    ok "sensor with no hub keeps running"
else
    bad "sensor with no hub (exit=$FAKE_STATUS, output: $FAKE_OUT)"
fi

# 7. Unusable socket path: hub exits 1 with an error message.
$WRAP "$HUB" "$TMP/missing/deeper/hub.sock" >"$OUT" 2>&1
BAD_STATUS=$?
if [ "$BAD_STATUS" = 1 ] && grep -q 'cannot create directory' "$OUT"; then
    ok "bad socket path: exit 1 with error"
else
    bad "bad socket path (exit=$BAD_STATUS)"
fi

echo "passed=$pass failed=$fail"
[ "$fail" = 0 ]
