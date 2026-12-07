#!/usr/bin/env bash
# test_sensors.sh - run both sensor programs against the real hub, using the
# mock I2C bus in place of hardware.
#
# Usage: tests/test_sensors.sh HUB MOCK_LIGHT MOCK_CLIMATE
set -u

HUB=$1
LIGHT=$2
CLIMATE=$3
# Short path: Unix socket paths must be under 108 bytes.
D=$(mktemp -d /tmp/rt-sensors.XXXXXX) || exit 1
SOCK=$D/hub.sock
LOG=$D/hub.log
HPID= LPID= CPID=
pass=0
fail=0

cleanup() {
    for p in $LPID $CPID $HPID; do kill "$p" 2>/dev/null; done
    wait 2>/dev/null
    rm -rf "$D"
}
trap cleanup EXIT

check() { # name, command...
    local name=$1
    shift
    if "$@"; then
        echo "PASS: $name"
        pass=$((pass + 1))
    else
        echo "FAIL: $name"
        fail=$((fail + 1))
    fi
}

count() { grep -c -- "$1" "$LOG"; }
at_least() { [ "$(count "$1")" -ge "$2" ]; }
never() { ! grep -qE -- "$1" "$D"/hub*.out "$LOG"; }
start_hub() {
    "$HUB" "$SOCK" "$LOG" >"$D/hub$1.out" 2>&1 &
    HPID=$!
    for _ in $(seq 50); do [ -S "$SOCK" ] && return; sleep 0.1; done
    echo "FAIL: hub did not start" >&2
    exit 1
}
stop() { kill "$1"; wait "$1"; }

start_hub 1
"$LIGHT" --sock "$SOCK" >"$D/light.out" 2>&1 &
LPID=$!
"$CLIMATE" --sock "$SOCK" >"$D/climate.out" 2>&1 &
CPID=$!

sleep 12
check "light reading about once a second" at_least '"measurement":"light"' 10
check "temperature logged" at_least '"measurement":"temperature","value":25.08' 1
check "humidity logged" at_least '"measurement":"humidity"' 1
check "pressure logged" at_least '"measurement":"pressure"' 1

# Hub restart: buffered readings arrive and nothing is counted as lost.
stop "$HPID"
before=$(count '"measurement":"light"')
sleep 6
start_hub 2
sleep 3
check "readings from the outage were resent" at_least '"measurement":"light"' $((before + 8))
check "no message counted as lost after a hub restart" never 'lost [0-9]+ message|"event":"messages_lost"'

# Unplug, then plug back in.
kill -USR1 "$LPID" "$CPID"
sleep 12
check "unplugged light sensor reports read_error" at_least '"sensor":"veml7700".*"state":"read_error"' 1
check "unplugged climate sensor reports read_error" at_least '"sensor":"bme280".*"state":"read_error"' 1
check "heartbeats keep an unplugged sensor from being flagged missing" never 'sensor_missing'
kill -USR1 "$LPID" "$CPID"
sleep 24
check "light sensor reports recovered" at_least '"sensor":"veml7700".*"state":"recovered"' 1
check "climate sensor reports recovered" at_least '"sensor":"bme280".*"state":"recovered"' 1

stop "$LPID"; lrc=$?
stop "$CPID"; crc=$?
LPID= CPID=
check "both sensors exit 0 on SIGTERM" [ "$lrc$crc" = 00 ]
stop "$HPID"
HPID=
check "hub rejected no message" never 'rejected=[1-9]|hub: reject'

echo "passed=$pass failed=$fail"
[ "$fail" = 0 ]
