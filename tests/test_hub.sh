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
LOG=$TMP/roomtrace.log # the hub's default (/var/lib/roomtrace) needs the Pi setup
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

# Lines already in $LOG when this hub run started: readings counts after them.
LOG_BASE=0
set_log_base() {
    if [ -e "$LOG" ]; then LOG_BASE=$(wc -l <"$LOG"); else LOG_BASE=0; fi
}

# Number of readings this hub run has written to the log (readings are
# logged, not printed).
readings() {
    tail -n +$((LOG_BASE + 1)) "$LOG" 2>/dev/null | grep -c '"msg":{"type":"reading"'
}

# Wait until this hub run has logged at least N readings.
wait_readings() {
    for _ in $(seq 1 "$LIMIT"); do
        [ "$(readings)" -ge "$1" ] && return 0
        sleep 0.1
    done
    return 1
}

# Start a hub on $SOCK, logging to $LOG, with any extra arguments given;
# returns once it reports it is listening.
start_hub() {
    rm -f "$OUT"
    set_log_base
    $WRAP "$HUB" "$SOCK" "$LOG" "$@" >"$OUT" 2>&1 &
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
    wait_readings 100
    stop_hub
    if grep -q 'received=100 rejected=0' "$OUT" && [ "$HUB_STATUS" = 0 ] &&
       [ "$(readings)" = 100 ] && ! grep -q '"type":"reading"' "$OUT"; then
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
    wait_readings 1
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
    wait_readings 1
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
        wait_readings 1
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
$WRAP "$HUB" "$TMP/missing/deeper/hub.sock" "$LOG" >"$OUT" 2>&1
BAD_STATUS=$?
if [ "$BAD_STATUS" = 1 ] && grep -q 'cannot create directory' "$OUT"; then
    ok "bad socket path: exit 1 with error"
else
    bad "bad socket path (exit=$BAD_STATUS)"
fi

# Message builders (field order as in roomtrace_msg.h):
#   reading SEQ SENSOR MEASUREMENT TIMESTAMP VALUE UNIT
#   heartbeat SEQ SENSOR TIMESTAMP
#   status SEQ SENSOR TIMESTAMP STATE [DETAIL]
reading() {
    printf '{"type":"reading","seq":%s,"sensor":"%s","timestamp":"%s","measurement":"%s","value":%s,"unit":"%s"}' \
        "$1" "$2" "$4" "$3" "$5" "$6"
}
heartbeat() {
    printf '{"type":"heartbeat","seq":%s,"sensor":"%s","timestamp":"%s"}' "$1" "$2" "$3"
}
status() {
    if [ $# -ge 5 ]; then
        printf '{"type":"status","seq":%s,"sensor":"%s","timestamp":"%s","state":"%s","detail":"%s"}' \
            "$1" "$2" "$3" "$4" "$5"
    else
        printf '{"type":"status","seq":%s,"sensor":"%s","timestamp":"%s","state":"%s"}' \
            "$1" "$2" "$3" "$4"
    fi
}
TS=2026-12-05T16:09:00.123Z
GOOD=$(reading 0 bme280 temperature "$TS" 22.41 C)
LONG_DETAIL=$(printf 'd%.0s' $(seq 1 65))

# 8. Each kind of invalid message is rejected with its reason; hub keeps running.
BAD_WHY=(
    "not valid JSON"
    "not a JSON object"
    "text after the JSON object"
    "wrong fields for its type"
    "wrong fields for its type"
    "sensor and timestamp must be strings"
    "measurement and unit must be strings"
    "value must be a number"
    "value is not finite"
    "bad timestamp"
    "bad timestamp"
    "unknown sensor/measurement/unit combination"
    "value out of range"
    "value out of range"
    "contains a backslash"
    "missing or unknown type"
    "missing or unknown type"
    "seq must be a whole number from 0 to 2^53-1"
    "seq must be a whole number from 0 to 2^53-1"
    "seq must be a whole number from 0 to 2^53-1"
    "seq must be a whole number from 0 to 2^53-1"
    "unknown sensor"
    "wrong fields for its type"
    "wrong fields for its type"
    "unknown state"
    "detail must be a string of at most 64 characters"
    "detail must be a string of at most 64 characters"
)
BAD_MSG=(
    '{"type":"reading",'
    '[1,2,3]'
    "$GOOD"$'\n'
    "${GOOD%\}},\"extra\":1}"
    "{\"type\":\"reading\",\"seq\":0,\"sensor\":\"bme280\",\"sensor\":\"bme280\",\"timestamp\":\"$TS\",\"measurement\":\"temperature\",\"value\":22.41}"
    "$(reading 0 7 temperature "$TS" 22.41 C | sed 's/"7"/7/')"
    "$(reading 0 bme280 5 "$TS" 22.41 C | sed 's/"5"/5/')"
    "$(reading 0 bme280 temperature "$TS" '"22.41"' C)"
    "$(reading 0 bme280 temperature "$TS" 1e999 C)"
    "$(reading 0 bme280 temperature "2026-12-05 16:09:00.123Z" 22.41 C)"
    "$(reading 0 bme280 temperature "2026-13-05T16:09:00.123Z" 22.41 C)"
    "$(reading 0 bme280 light "$TS" 300 lux)"
    "$(reading 0 bme280 temperature "$TS" 150 C)"
    "$(reading 0 veml7700 light "$TS" -1 lux)"
    "$(reading 0 "$(printf 'bme\134u0032')" temperature "$TS" 22.41 C)"
    "$(heartbeat 0 bme280 "$TS" | sed 's/"type"/"kind"/')"
    "$(heartbeat 0 bme280 "$TS" | sed 's/"heartbeat"/"alarm"/')"
    "$(heartbeat -1 bme280 "$TS")"
    "$(heartbeat 1.5 bme280 "$TS")"
    "$(heartbeat '"3"' bme280 "$TS")"
    "$(heartbeat 9007199254740992 bme280 "$TS")"
    "$(heartbeat 0 bme999 "$TS")"
    "$(heartbeat 0 bme280 "$TS" | sed 's/}$/,"value":1}/')"
    "{\"type\":\"status\",\"seq\":0,\"sensor\":\"bme280\",\"timestamp\":\"$TS\",\"detail\":\"x\"}"
    "$(status 0 bme280 "$TS" broken)"
    "$(status 0 bme280 "$TS" read_error "$LONG_DETAIL")"
    "$(status 0 bme280 "$TS" read_error x | sed 's/"x"/5/')"
)
if start_hub; then
    for m in "${BAD_MSG[@]}"; do
        "$FAKE" "$SOCK" 1 0 "$m" >/dev/null
    done
    "$FAKE" "$SOCK" 1 0 "$GOOD" >/dev/null
    wait_readings 1
    stop_hub
    missing=
    for i in "${!BAD_WHY[@]}"; do
        # Each case must be rejected for its own reason, in send order.
        line=$(grep 'hub: reject invalid message' "$OUT" | sed -n "$((i + 1))p")
        case $line in
            *"(${BAD_WHY[$i]})"*) ;;
            *) missing="$missing [case $((i + 1)): ${BAD_WHY[$i]}]" ;;
        esac
    done
    if [ -z "$missing" ] &&
       grep -q "received=1 rejected=${#BAD_MSG[@]} " "$OUT" && [ "$HUB_STATUS" = 0 ]; then
        ok "invalid messages rejected with reasons, hub keeps running"
    else
        bad "invalid messages rejected (exit=$HUB_STATUS)$missing"
    fi
else
    bad "hub did not start"
fi

# 9. Every valid sensor/measurement/unit combination is accepted, range ends included.
GOOD_MSG=(
    "$(reading 0 bme280 temperature "$TS" -40 C)"
    "$(reading 1 bme280 temperature "$TS" 85 C)"
    "$(reading 2 bme280 humidity "$TS" 45.2 %RH)"
    "$(reading 3 bme280 pressure "$TS" 1013.25 hPa)"
    "$(reading 0 veml7700 light "$TS" 0 lux)"
    "$(reading 1 veml7700 light "$TS" 120000 lux)"
)
if start_hub; then
    for m in "${GOOD_MSG[@]}"; do
        "$FAKE" "$SOCK" 1 0 "$m" >/dev/null
    done
    wait_readings "${#GOOD_MSG[@]}"
    stop_hub
    if grep -q "received=${#GOOD_MSG[@]} rejected=0 heartbeats=0 lost=0\$" "$OUT" &&
       [ "$HUB_STATUS" = 0 ]; then
        ok "all valid sensor/measurement/unit combinations accepted"
    else
        bad "valid combinations accepted (exit=$HUB_STATUS)"
    fi
else
    bad "hub did not start"
fi

# 10. Heartbeats are counted but not printed; status messages are printed.
HB_MSG=(
    "$(heartbeat 0 bme280 "$TS")"
    "$(heartbeat 0 veml7700 "$TS")"
    "$(status 1 bme280 "$TS" read_error "i2c read failed")"
    "$(status 2 bme280 "$TS" recovered)"
    "$(heartbeat 3 bme280 "$TS")"
    "$(status 4 bme280 "$TS" ok "")"
    "$(status 1 veml7700 "$TS" not_found)"
)
if start_hub; then
    for m in "${HB_MSG[@]}"; do
        "$FAKE" "$SOCK" 1 0 "$m" >/dev/null
    done
    wait_for 'hub: status' 4
    stop_hub
    if grep -qx 'hub: status bme280 read_error: i2c read failed' "$OUT" &&
       grep -qx 'hub: status bme280 recovered' "$OUT" &&
       grep -qx 'hub: status bme280 ok' "$OUT" &&
       grep -qx 'hub: status veml7700 not_found' "$OUT" &&
       ! grep -q '"heartbeat"' "$OUT" &&
       grep -q 'received=7 rejected=0 heartbeats=3 lost=0$' "$OUT" && [ "$HUB_STATUS" = 0 ]; then
        ok "heartbeats counted silently, status messages printed"
    else
        bad "heartbeats and status messages (exit=$HUB_STATUS)"
    fi
else
    bad "hub did not start"
fi

# 11. A seq gap is reported as lost messages; a seq drop as a restart.
SEQ_MSG=(
    "$(reading 0 bme280 temperature "$TS" 22.0 C)"
    "$(reading 1 bme280 temperature "$TS" 22.0 C)"
    "$(reading 4 bme280 temperature "$TS" 22.0 C)"
    "$(heartbeat 5 bme280 "$TS")"
    "$(reading 0 bme280 temperature "$TS" 22.0 C)"
)
if start_hub; then
    for m in "${SEQ_MSG[@]}"; do
        "$FAKE" "$SOCK" 1 0 "$m" >/dev/null
    done
    wait_readings 4
    stop_hub
    if grep -qx 'hub: bme280 lost 2 message(s): seq 4, expected 2' "$OUT" &&
       grep -qx 'hub: bme280 seq reset to 0 (expected 6): sensor restarted?' "$OUT" &&
       grep -q 'received=5 rejected=0 heartbeats=1 lost=2$' "$OUT" && [ "$HUB_STATUS" = 0 ]; then
        ok "seq gap counted as lost, seq drop reported as restart"
    else
        bad "seq gap and reset (exit=$HUB_STATUS)"
    fi
else
    bad "hub did not start"
fi

# 12. A sensor sending every second is not flagged; once it goes quiet it is
#     flagged missing after RT_HEARTBEAT_TIMEOUT_MS (5 s), and back when it
#     returns. veml7700, never heard from, is flagged once, as never seen,
#     no sooner than the 10 s startup grace.
if start_hub; then
    "$FAKE" "$SOCK" 7 1000 >/dev/null # 7 readings, 1 s apart, seq 0..6
    early_missing=$(grep -c 'missing' "$OUT")
    SAVED_LIMIT=$LIMIT
    LIMIT=$((LIMIT + 80))
    wait_for 'hub: bme280 missing' 1
    LIMIT=$SAVED_LIMIT
    "$FAKE" "$SOCK" 1 0 "$(heartbeat 7 bme280 "$TS")" >/dev/null
    wait_for 'hub: bme280 back after' 1
    wait_for 'hub: veml7700 missing' 1
    stop_hub
    quiet=$(sed -n 's/^hub: bme280 missing: nothing heard for \([0-9]*\) ms$/\1/p' "$OUT")
    never=$(sed -n 's/^hub: veml7700 missing: nothing heard since the hub started (\([0-9]*\) ms)$/\1/p' "$OUT")
    if [ "$early_missing" = 0 ] && [ -n "$quiet" ] && [ "$quiet" -ge 5000 ] &&
       grep -q 'hub: bme280 back after' "$OUT" &&
       [ "$(grep -c 'veml7700' "$OUT")" = 1 ] && [ -n "$never" ] && [ "$never" -ge 10000 ] &&
       tail -n +$((LOG_BASE + 1)) "$LOG" | grep -q '"event":"sensor_missing","sensor":"veml7700","quiet_ms":[0-9]*,"seen":false' &&
       tail -n +$((LOG_BASE + 1)) "$LOG" | grep -q '"event":"sensor_missing","sensor":"bme280","quiet_ms":[0-9]*,"seen":true' &&
       grep -q 'received=8 rejected=0 heartbeats=1 lost=0$' "$OUT" && [ "$HUB_STATUS" = 0 ]; then
        ok "quiet sensor flagged missing after 5 s, then back"
    else
        bad "missing and back (exit=$HUB_STATUS, early=$early_missing, quiet=$quiet, never-seen=$never)"
    fi
else
    bad "hub did not start"
fi

# 13. Heartbeat and status messages built with the header's sender formats
#     (RT_HEARTBEAT_FMT, RT_STATUS_FMT) are accepted.
if start_hub; then
    "$FAKE" "$SOCK" 3 0 @heartbeat >/dev/null
    "$FAKE" "$SOCK" 2 0 @status >/dev/null
    wait_for 'hub: status' 2
    stop_hub
    if [ "$(grep -cx 'hub: status veml7700 ok' "$OUT")" = 2 ] &&
       grep -q 'received=5 rejected=0 heartbeats=3 lost=0$' "$OUT" && [ "$HUB_STATUS" = 0 ]; then
        ok "header heartbeat and status formats accepted"
    else
        bad "header heartbeat and status formats (exit=$HUB_STATUS)"
    fi
else
    bad "hub did not start"
fi

# 14. Limits are inclusive: a 64-character detail and seq 2^53-1 are accepted.
DETAIL64=$(printf 'd%.0s' $(seq 1 64))
if start_hub; then
    "$FAKE" "$SOCK" 1 0 "$(status 0 bme280 "$TS" read_error "$DETAIL64")" >/dev/null
    "$FAKE" "$SOCK" 1 0 "$(heartbeat 9007199254740991 veml7700 "$TS")" >/dev/null
    "$FAKE" "$SOCK" 1 0 "$(status 1 bme280 "$TS" recovered)" >/dev/null
    wait_for 'hub: status' 2
    stop_hub
    if grep -qx "hub: status bme280 read_error: $DETAIL64" "$OUT" &&
       grep -q 'received=3 rejected=0 heartbeats=1 lost=0$' "$OUT" && [ "$HUB_STATUS" = 0 ]; then
        ok "64-character detail and maximum seq accepted"
    else
        bad "detail and seq limits (exit=$HUB_STATUS)"
    fi
else
    bad "hub did not start"
fi

# 15. Readings, status messages and hub events are logged in order with
#     seq 0, 1, 2, ...; heartbeats are not logged.
rm -f "$LOG" "$LOG.tail"
if start_hub; then
    for m in "$(reading 0 bme280 temperature "$TS" 21.5 C)" \
             "$(reading 1 bme280 humidity "$TS" 40 %RH)" \
             "$(heartbeat 2 bme280 "$TS")" \
             "$(status 3 bme280 "$TS" read_error "i2c read failed")" \
             "$(reading 6 bme280 pressure "$TS" 1010 hPa)"; do
        "$FAKE" "$SOCK" 1 0 "$m" >/dev/null
    done
    wait_readings 3
    stop_hub
    # Expected records: hub_start, reading, reading, status, messages_lost,
    # reading, hub_stop.
    seqs=$(awk '{printf "%s ", $3}' "$LOG")
    if [ "$seqs" = "0 1 2 3 4 5 6 " ] &&
       [ "$(grep -c '^RT1 [0-9a-f]\{8\} [0-9]* [0-9]* {"rx":"20' "$LOG")" = 7 ] &&
       sed -n 1p "$LOG" | grep -q '"event":"hub_start","records":0}$' &&
       sed -n 2p "$LOG" | grep -q '"msg":{"type":"reading","seq":0,' &&
       sed -n 4p "$LOG" | grep -q '"state":"read_error","detail":"i2c read failed"' &&
       sed -n 5p "$LOG" | grep -q '"event":"messages_lost","sensor":"bme280","lost":2,' &&
       sed -n 6p "$LOG" | grep -q '"msg":{"type":"reading","seq":6,' &&
       sed -n 7p "$LOG" | grep -q '"event":"hub_stop","received":5,"rejected":0,"heartbeats":1,"lost":2,"exit":0}$' &&
       ! grep -q '"heartbeat"' "$LOG" &&
       grep -q 'hub: log records=7 ' "$OUT" && [ "$HUB_STATUS" = 0 ]; then
        ok "readings, status and events logged in order; heartbeats not logged"
    else
        bad "log contents (exit=$HUB_STATUS, seqs=$seqs)"
        cat "$LOG"
    fi
else
    bad "hub did not start"
fi

# 16. A clean restart keeps every record (all pass the CRC check) and
#     continues the seq.
if start_hub; then
    stop_hub
    if grep -qx "hub: log $LOG: 7 records" "$OUT" && ! grep -q 'log recovered' "$OUT" &&
       [ "$(awk '{printf "%s ", $3}' "$LOG")" = "0 1 2 3 4 5 6 7 8 " ] &&
       [ ! -e "$LOG.tail" ] && [ "$HUB_STATUS" = 0 ]; then
        ok "clean restart keeps all records and continues seq"
    else
        bad "clean restart (exit=$HUB_STATUS)"
    fi
else
    bad "hub did not start"
fi

# 17. After kill -9 and a partial record at the end (as a power cut mid-write
#     can leave), the hub cuts the partial record, saves it to .tail, logs
#     the recovery, and continues the seq.
rm -f "$LOG" "$LOG.tail"
GARBAGE='RT1 0badc0de 2 50 {"rx":"2026'
if start_hub; then
    "$FAKE" "$SOCK" 1 0 "$(reading 0 bme280 temperature "$TS" 21.5 C)" >/dev/null
    wait_readings 1
    kill -9 "$HUB_PID"
    wait "$HUB_PID" 2>/dev/null
    HUB_PID=
    printf '%s' "$GARBAGE" >>"$LOG"
    if start_hub; then
        stop_hub
        if grep -qx "hub: log $LOG: 2 records" "$OUT" &&
           grep -q "hub: log recovered: cut ${#GARBAGE} bytes after record 2" "$OUT" &&
           [ "$(cat "$LOG.tail")" = "$GARBAGE" ] &&
           [ "$(awk '{printf "%s ", $3}' "$LOG")" = "0 1 2 3 4 " ] &&
           sed -n 3p "$LOG" | grep -q '"event":"hub_start","records":2}$' &&
           sed -n 4p "$LOG" | grep -q "\"event\":\"log_recovered\",\"kept\":2,\"cut_bytes\":${#GARBAGE}}\$" &&
           [ "$HUB_STATUS" = 0 ]; then
            ok "partial record after kill -9 cut, saved to .tail, seq continues"
        else
            bad "recovery after kill -9 (exit=$HUB_STATUS)"
            cat "$LOG"
        fi
    else
        bad "hub did not restart after kill -9"
    fi
else
    bad "hub did not start"
fi

# 18. Unusable log path: hub exits 1 before creating its socket.
rm -f "$SOCK"
$WRAP "$HUB" "$SOCK" "$TMP/no/such/dir/roomtrace.log" >"$OUT" 2>&1
BAD_STATUS=$?
if [ "$BAD_STATUS" = 1 ] && grep -q 'log: cannot open' "$OUT" && [ ! -e "$SOCK" ]; then
    ok "bad log path: exit 1 with error, no socket"
else
    bad "bad log path (exit=$BAD_STATUS)"
fi

# 19. Hourly health record, at a 1 s interval: every hub_heartbeat's counts
#     match the log (received = messages logged + heartbeats counted;
#     records = records before it), the sensor states and RSS are right, and
#     heartbeats come about 1 s apart. A bad interval exits 1.
rm -f "$LOG" "$LOG.tail" "$OUT"
$WRAP "$HUB" "$SOCK" "$LOG" 1 >"$OUT" 2>&1 &
HUB_PID=$!
if wait_for 'hub: listening' 1; then
    "$FAKE" "$SOCK" 1 0 '{"bad":1}' >/dev/null
    "$FAKE" "$SOCK" 1 0 "$(heartbeat 100 bme280 "$TS")" >/dev/null
    "$FAKE" "$SOCK" 4 1000 >/dev/null # 4 readings over 4 s, seq 0..3
    wait_for 'hub: heartbeat' 4
    proc_rss=$(awk '/^VmRSS:/ {print $2}' "/proc/$HUB_PID/status")
    stop_hub
    # Check each hub_heartbeat against the records before it.
    check=$(awk '
        function num(key,   m) {
            if (!match($0, "\"" key "\":[0-9]+")) return -1
            m = substr($0, RSTART, RLENGTH); sub(/.*:/, "", m); return m + 0
        }
        function ts_ms(   t) {
            match($0, /"rx":"[^"]*"/); t = substr($0, RSTART + 17, 12)
            return ((substr(t, 1, 2) * 60 + substr(t, 4, 2)) * 60 + substr(t, 7, 6)) * 1000
        }
        /"msg":/ { msgs++ }
        /"event":"hub_heartbeat"/ {
            hb++
            if (num("received") != msgs + num("heartbeats")) bad = bad " received@" NR
            if (num("records") != NR - 1) bad = bad " records@" NR
            if (num("uptime_s") < prev_up) bad = bad " uptime@" NR
            prev_up = num("uptime_s"); rss = num("rss_kb")
            t = ts_ms(); if (hb > 1 && (t - prev_t < 900 || t - prev_t > 2100)) bad = bad " gap@" NR
            prev_t = t; last = $0
        }
        END {
            if (last !~ /"rejected":1,"heartbeats":1,/) bad = bad " last-counts"
            if (last !~ /\{"sensor":"bme280","seen":true,"missing":false,"quiet_ms":[0-9]+\}/) bad = bad " bme280"
            if (last !~ /\{"sensor":"veml7700","seen":false,"missing":false,"quiet_ms":null\}/) bad = bad " veml7700"
            printf "%d %d%s\n", hb, rss, bad
        }' "$LOG")
    hb=${check%% *}
    rest=${check#* }
    rss=${rest%% *}
    problems=${rest#"$rss"}
    if [ "$hb" -ge 3 ] && [ -z "$problems" ] && [ -n "$proc_rss" ] && [ "$rss" -gt 0 ] &&
       [ $((rss * 2)) -gt "$proc_rss" ] && [ "$rss" -lt $((proc_rss * 2)) ] &&
       [ "$HUB_STATUS" = 0 ]; then
        ok "hub heartbeat records: counts, sensor states, RSS, 1 s interval"
    else
        bad "hub heartbeat records (exit=$HUB_STATUS, heartbeats=$hb, rss=$rss vs $proc_rss, problems:$problems)"
        cat "$LOG"
    fi
else
    bad "hub did not start"
fi
bad_iv=0
for iv in 0 -1 abc 86401 ""; do
    $WRAP "$HUB" "$SOCK" "$LOG" "$iv" >"$OUT" 2>&1
    [ $? = 1 ] && grep -q 'heartbeat_seconds must be 1 to 86400' "$OUT" || bad_iv=1
done
if [ "$bad_iv" = 0 ]; then
    ok "bad heartbeat interval: exit 1"
else
    bad "bad heartbeat interval accepted"
fi

# 21. Watchdog lines (RT_WATCHDOG_FD): "alive" first and at least every
#     ~1.5 s, then "missing bme280" when it goes quiet and "back bme280"
#     when it returns, and nothing else.
WD=$TMP/wd.out
rm -f "$OUT" "$WD"
RT_WATCHDOG_FD=3 $WRAP "$HUB" "$SOCK" "$LOG" 3>"$WD" >"$OUT" 2>&1 &
HUB_PID=$!
if wait_for 'hub: listening' 1; then
    start=$(date +%s%N)
    "$FAKE" "$SOCK" 1 0 "$(reading 0 bme280 temperature "$TS" 21.5 C)" >/dev/null
    SAVED_LIMIT=$LIMIT
    LIMIT=$((LIMIT + 80))
    wait_for 'hub: bme280 missing' 1
    LIMIT=$SAVED_LIMIT
    "$FAKE" "$SOCK" 1 0 "$(reading 1 bme280 temperature "$TS" 21.5 C)" >/dev/null
    wait_for 'hub: bme280 back after' 1
    stop_hub
    secs=$(( ($(date +%s%N) - start) / 1000000000 ))
    alive=$(grep -cx 'alive' "$WD")
    others=$(grep -vx 'alive' "$WD" | tr '\n' '|')
    if [ "$(head -n 1 "$WD")" = alive ] && [ "$others" = "missing bme280|back bme280|" ] &&
       [ "$alive" -ge $((secs * 2 / 3)) ] && [ "$HUB_STATUS" = 0 ]; then
        ok "watchdog lines: alive, missing, back"
    else
        bad "watchdog lines (exit=$HUB_STATUS, alive=$alive in ${secs}s, others=$others)"
    fi
else
    bad "hub did not start"
fi

# 22. A bad RT_WATCHDOG_FD exits 1 before doing anything.
bad_fd=0
for v in abc 2 -1 99 ""; do
    rm -f "$SOCK"
    RT_WATCHDOG_FD=$v $WRAP "$HUB" "$SOCK" "$LOG" >"$OUT" 2>&1
    [ $? = 1 ] && grep -q 'RT_WATCHDOG_FD' "$OUT" && [ ! -e "$SOCK" ] || bad_fd=1
done
if [ "$bad_fd" = 0 ]; then
    ok "bad RT_WATCHDOG_FD: exit 1"
else
    bad "bad RT_WATCHDOG_FD accepted"
fi

# 23. If the supervisor's end of the pipe closes, the hub keeps working
#     (no SIGPIPE death): it stops the watchdog lines and still receives.
rm -f "$OUT"
set_log_base
RT_WATCHDOG_FD=3 $WRAP "$HUB" "$SOCK" "$LOG" 3> >(exec true) >"$OUT" 2>&1 &
HUB_PID=$!
if wait_for 'hub: listening' 1 && wait_for 'hub: watchdog pipe: Broken pipe' 1; then
    "$FAKE" "$SOCK" 1 0 >/dev/null
    wait_readings 1
    stop_hub
    if [ "$(readings)" -ge 1 ] && [ "$HUB_STATUS" = 0 ]; then
        ok "closed watchdog pipe: hub keeps running"
    else
        bad "closed watchdog pipe (exit=$HUB_STATUS)"
    fi
else
    bad "closed watchdog pipe: hub died or no EPIPE report"
    [ -n "$HUB_PID" ] && stop_hub
fi

# 24. Readings are logged but not printed; the output holds only events:
#     here startup, one reject, one status message, and shutdown.
rm -f "$LOG" "$LOG.tail"
if start_hub; then
    for i in 0 1 2 3 4; do
        "$FAKE" "$SOCK" 1 0 "$(reading "$i" bme280 temperature "$TS" 21.5 C)" >/dev/null
    done
    "$FAKE" "$SOCK" 1 0 "$(heartbeat 5 bme280 "$TS")" >/dev/null
    "$FAKE" "$SOCK" 1 0 '{"bad":1}' >/dev/null
    "$FAKE" "$SOCK" 1 0 "$(status 6 bme280 "$TS" read_error "i2c read failed")" >/dev/null
    wait_for 'hub: status' 1
    stop_hub
    lines=$(grep -c '^hub: ' "$OUT") # the hub's own lines (valgrind adds its own)
    if [ "$(readings)" = 5 ] && ! grep -q '"type":"reading"' "$OUT" &&
       ! grep -q 'hub: recv' "$OUT" &&
       grep -qx 'hub: status bme280 read_error: i2c read failed' "$OUT" &&
       grep -q 'hub: reject invalid message' "$OUT" && [ "$lines" = 6 ] &&
       grep -q 'received=7 rejected=1 heartbeats=1 lost=0$' "$OUT" && [ "$HUB_STATUS" = 0 ]; then
        ok "readings logged, not printed; output is events only"
    else
        bad "quiet output (exit=$HUB_STATUS, readings logged=$(readings), output lines=$lines)"
    fi
else
    bad "hub did not start"
fi

# 28. Sensors never heard from: nothing reported during the 10 s startup
#     grace (not even at 5 s, the timeout for a sensor already heard from);
#     then each is reported missing exactly once, logged with "seen":false,
#     and sent to the watchdog; one that finally speaks is reported back.
#     The hourly record shows the silent one as missing and never seen.
WD=$TMP/wd28.out
rm -f "$OUT" "$WD"
set_log_base
RT_WATCHDOG_FD=3 $WRAP "$HUB" "$SOCK" "$LOG" 1 3>"$WD" >"$OUT" 2>&1 &
HUB_PID=$!
if wait_for 'hub: listening' 1; then
    start=$(date +%s%N)
    sleep 6
    early=$(grep -c 'missing' "$OUT")
    SAVED_LIMIT=$LIMIT
    LIMIT=$((LIMIT + 80))
    wait_for 'hub: veml7700 missing' 1
    wait_for 'hub: bme280 missing' 1
    LIMIT=$SAVED_LIMIT
    "$FAKE" "$SOCK" 1 0 "$(status 0 veml7700 "$TS" ok "")" >/dev/null
    wait_for 'hub: veml7700 back after' 1
    hbs=$(grep -c 'hub: heartbeat' "$OUT")
    wait_for 'hub: heartbeat' $((hbs + 2))
    stop_hub
    bme=$(sed -n 's/^hub: bme280 missing: nothing heard since the hub started (\([0-9]*\) ms)$/\1/p' "$OUT")
    veml=$(sed -n 's/^hub: veml7700 missing: nothing heard since the hub started (\([0-9]*\) ms)$/\1/p' "$OUT")
    others=$(grep -vx 'alive' "$WD" | sort | tr '\n' '|')
    new=$(tail -n +$((LOG_BASE + 1)) "$LOG")
    last_hb=$(grep '"event":"hub_heartbeat"' <<<"$new" | tail -n 1)
    if [ "$early" = 0 ] && [ -n "$bme" ] && [ "$bme" -ge 10000 ] && [ -n "$veml" ] && [ "$veml" -ge 10000 ] &&
       [ "$(grep -c 'missing' "$OUT")" = 2 ] &&
       [ "$others" = "back veml7700|missing bme280|missing veml7700|" ] &&
       [ "$(grep -c '"event":"sensor_missing",.*"seen":false' <<<"$new")" = 2 ] &&
       grep -q '"event":"sensor_back","sensor":"veml7700"' <<<"$new" &&
       grep -q '{"sensor":"bme280","seen":false,"missing":true,"quiet_ms":null}' <<<"$last_hb" &&
       grep -q '{"sensor":"veml7700","seen":true,"missing":false,"quiet_ms":[0-9]*}' <<<"$last_hb" &&
       [ "$HUB_STATUS" = 0 ]; then
        ok "never-heard sensors reported once after the 10 s grace, then back"
    else
        bad "never-heard sensors (exit=$HUB_STATUS early=$early bme=$bme veml=$veml watchdog=$others)"
        grep -E 'sensor_missing|sensor_back|hub_heartbeat' <<<"$new" | tail -n 4
    fi
else
    bad "hub did not start"
fi

# 29. NUL bytes: every datagram with a NUL anywhere is rejected for that
#     reason, including a complete valid reading with a NUL and junk (or a
#     second reading) after it, which a C-string parse would accept. They
#     are sent between valid readings (seq 0..8) and carry seqs that would
#     look like a gap or a restart if they were tracked: every valid reading
#     is logged once, in order, with no lost or restarted events; no NUL
#     reaches the log or the output; the hub keeps running and exits 0.
NULDIR=$TMP/nul
mkdir -p "$NULDIR"
nul_case() { # name, then printf format and args; writes $NULDIR/<name>
    local name=$1
    shift
    # shellcheck disable=SC2059 # the format is the point
    printf "$@" >"$NULDIR/$name"
}
HB5=$(heartbeat 5 bme280 "$TS") # reading + NUL + heartbeat fits in RT_MSG_MAX
nul_case end        '%s\000' "$(reading 1 bme280 temperature "$TS" 21.5 C)"
nul_case junk_after '%s\000garbage' "$(reading 2 bme280 temperature "$TS" 21.5 C)"
nul_case smuggled   '%s\000%s' "$(reading 3 bme280 temperature "$TS" 21.5 C)" "$HB5"
nul_case start      '\000%s' "$(reading 4 bme280 temperature "$TS" 21.5 C)"
nul_case in_string  '%s' "$(reading 100 bme280 temperature "$TS" 21.5 C)"
nul_case in_number  '%s' "$(reading 0 bme280 temperature "$TS" 21.5 C)"
# NUL inside the sensor name and inside the value (same lengths, byte replaced).
sed -i 's/"bme280"/"bme\x00280"/' "$NULDIR/in_string"
sed -i 's/"value":21.5/"value":21\x00.5/' "$NULDIR/in_number"
nul_case one        '\000'
head -c 256 /dev/zero >"$NULDIR/all_256" # RT_MSG_MAX NULs
CASES="end junk_after smuggled start in_string in_number one all_256"
ncases=0
for c in $CASES; do
    ncases=$((ncases + 1))
    [ "$(tr -cd '\000' <"$NULDIR/$c" | wc -c)" -ge 1 ] || bad "setup: $c has no NUL byte"
    # Within RT_MSG_MAX, so the NUL check is what rejects it, not the size.
    [ "$(stat -c %s "$NULDIR/$c")" -le 256 ] || bad "setup: $c is over 256 bytes"
done
if start_hub; then
    seq_v=0
    "$FAKE" "$SOCK" 1 0 "$(reading $seq_v bme280 temperature "$TS" 21.5 C)" >/dev/null
    for c in $CASES; do
        "$FAKE" "$SOCK" 1 0 "@file:$NULDIR/$c" >"$TMP/fake.out"
        grep -q 'sent=1 failed=0' "$TMP/fake.out" || bad "setup: $c not sent"
        seq_v=$((seq_v + 1))
        "$FAKE" "$SOCK" 1 0 "$(reading $seq_v bme280 temperature "$TS" 21.5 C)" >/dev/null
    done
    wait_readings $((seq_v + 1))
    stop_hub
    new=$(tail -n +$((LOG_BASE + 1)) "$LOG")
    logged=$(sed -n 's/.*"msg":{"type":"reading","seq":\([0-9]*\),.*/\1/p' <<<"$new" | tr '\n' ' ')
    want=$(seq 0 "$seq_v" | tr '\n' ' ')
    nuls_log=$(tail -n +$((LOG_BASE + 1)) "$LOG" | tr -cd '\000' | wc -c)
    nuls_out=$(tr -cd '\000' <"$OUT" | wc -c)
    rejects=$(grep -c '^hub: reject invalid message (contains a NUL byte)' "$OUT")
    if [ "$HUB_STATUS" = 0 ] && [ "$logged" = "$want" ] && [ "$rejects" = "$ncases" ] &&
       [ "$(grep -c '^hub: reject' "$OUT")" = "$ncases" ] &&
       grep -q "received=$((seq_v + 1)) rejected=$ncases heartbeats=0 lost=0\$" "$OUT" &&
       ! grep -qE 'messages_lost|sensor_restarted' <<<"$new" &&
       ! grep -qE 'lost [0-9]+ message|seq reset' "$OUT" &&
       [ "$nuls_log" = 0 ] && [ "$nuls_out" = 0 ]; then
        ok "NUL bytes: all $ncases cases rejected; readings 0-$seq_v logged in order, untouched"
    else
        bad "NUL bytes (exit=$HUB_STATUS logged=[$logged] rejects=$rejects NULs in log=$nuls_log output=$nuls_out)"
    fi
else
    bad "hub did not start"
fi

# Rotation tests use their own log directory and a 4 KB limit.
MAIN_LOG=$LOG
mkdir -p "$TMP/rot"
LOG=$TMP/rot/roomtrace.log
ROT_MAX=4096

# Every log file, oldest first: <log>.N ... <log>.1, then <log>.
all_logs() {
    local k
    for k in $(seq 99 -1 1); do
        [ -e "$LOG.$k" ] && cat "$LOG.$k"
    done
    cat "$LOG"
}

# "" if the records in all_logs have consecutive log seqs and every file is
# within ROT_MAX bytes; otherwise what is wrong.
rot_problems() {
    local f
    for f in "$LOG" "$LOG".[0-9]*; do
        [ -e "$f" ] && [ "$(stat -c %s "$f")" -gt "$ROT_MAX" ] && echo "big:$f"
    done
    all_logs | awk '$1 != "RT1" { print "bad-line:" NR; next }
                    NR > 1 && $3 != prev + 1 { print "seq:" prev "->" $3 }
                    { prev = $3 }'
}

# The sensor seqs of all readings, in log order, on one line.
reading_seqs() {
    all_logs | sed -n 's/.*"msg":{"type":"reading","seq":\([0-9]*\),.*/\1/p' | tr '\n' ' '
}

# 25. Rotation loses no reading: with room to keep every file, all 300
#     readings are in the files in order, log seqs run unbroken across
#     files, no file passes the limit, each rotation is printed and counted
#     in the hub_heartbeat. A kill -9 right after rotations and a restart
#     continue the log seq.
# The sender is paced (5 ms) so the socket queue never fills while the hub
# fsyncs a rotation: a sender that fills it drops datagrams (it never
# blocks), which is the sensor side, not the log, losing them.
if start_hub 1 4 50; then
    sent=$("$FAKE" "$SOCK" 300 5)
    wait_readings 300
    wait_for 'hub: heartbeat' 1
    stop_hub
    files=$(ls "$LOG".[0-9]* 2>/dev/null | wc -l)
    rotated=$(grep -c '^hub: log rotated: started a new' "$OUT")
    want=$(seq 0 299 | tr '\n' ' ')
    hb_rot=$(grep '"event":"hub_heartbeat"' "$LOG" | tail -n 1 | grep -o '"rotations":[0-9]*' | grep -o '[0-9]*$')
    if [ "$HUB_STATUS" = 0 ] && [ "$sent" = "fake_sensor: sent=300 failed=0" ] &&
       [ "$files" -ge 5 ] && [ "$rotated" = "$files" ] &&
       [ "$(reading_seqs)" = "$want" ] && [ -z "$(rot_problems)" ] &&
       [ -n "$hb_rot" ] && [ "$hb_rot" -ge 1 ] && [ "$hb_rot" -le "$rotated" ] &&
       grep -q '"rotate_errors":0' "$LOG"; then
        ok "rotation keeps all 300 readings in order across $files files"
    else
        bad "rotation lost or misordered readings (exit=$HUB_STATUS $sent files=$files rotated=$rotated hb_rotations=$hb_rot problems: $(rot_problems | head -5))"
    fi
    # Crash and restart: seq continues across the restart and the files.
    last=$(all_logs | tail -n 1 | awk '{ print $3 }')
    if start_hub 1 4 50; then
        sent2=$("$FAKE" "$SOCK" 200 5)
        wait_readings 200
        kill -9 "$HUB_PID"; wait "$HUB_PID" 2>/dev/null; HUB_PID=
        start_hub 1 4 50 && stop_hub
        if [ -z "$(rot_problems)" ] && [ "$HUB_STATUS" = 0 ] &&
           [ "$sent2" = "fake_sensor: sent=200 failed=0" ] &&
           [ "$(all_logs | awk '{ print $3 }' | head -n 1)" = 0 ] &&
           [ "$(all_logs | grep -c '"msg":{"type":"reading"')" = 500 ] &&
           [ "$(all_logs | tail -n 1 | awk '{ print $3 }')" -gt "$last" ]; then
            ok "kill -9 after rotations: restart continues the log seq, 500 readings kept"
        else
            bad "restart after rotations (exit=$HUB_STATUS problems: $(rot_problems | head -5))"
        fi
    else
        bad "hub did not restart"
    fi
else
    bad "hub did not start with rotation arguments"
fi

# 26. Retention: with keep 2, only <log>, <log>.1 and <log>.2 remain; the
#     newest reading is kept, the oldest are gone, and what is kept is
#     unbroken.
rm -f "$LOG" "$LOG".*
if start_hub 3600 4 2; then
    "$FAKE" "$SOCK" 300 5 >/dev/null
    wait_readings 300
    stop_hub
    seqs=$(reading_seqs)
    if [ "$HUB_STATUS" = 0 ] && [ -e "$LOG.1" ] && [ -e "$LOG.2" ] && [ ! -e "$LOG.3" ] &&
       [ "${seqs##* 299 }" = "" ] && [ "${seqs%% *}" -gt 0 ] && [ -z "$(rot_problems)" ] &&
       [ "$(all_logs | wc -c)" -le $((3 * ROT_MAX)) ]; then
        ok "keep 2: three files at most, newest readings kept (oldest kept: ${seqs%% *})"
    else
        bad "retention (exit=$HUB_STATUS files: $(ls "$TMP/rot" | tr '\n' ' ') problems: $(rot_problems | head -5))"
    fi
else
    bad "hub did not start"
fi

# 27. Bad log_max_kb or log_keep: exit 1 before creating the socket.
bad_rot=0
for a in "0 30" "3 30" "abc 30" "1048577 30" "16 0" "16 -1" "16 1001" "16 x"; do
    rm -f "$SOCK"
    # shellcheck disable=SC2086
    $WRAP "$HUB" "$SOCK" "$LOG" 3600 $a >"$OUT" 2>&1
    [ $? = 1 ] && [ ! -e "$SOCK" ] && grep -qE 'log_max_kb must be|log_keep must be' "$OUT" || bad_rot=1
done
if [ "$bad_rot" = 0 ]; then
    ok "bad log_max_kb or log_keep: exit 1"
else
    bad "bad rotation argument accepted ($a)"
fi
LOG=$MAIN_LOG

echo "passed=$pass failed=$fail"
[ "$fail" = 0 ]
