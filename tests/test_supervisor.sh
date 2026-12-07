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

# Readings the hub(s) have written to HUBLOG (readings are logged, not printed).
hub_readings() {
    local n
    n=$(grep -c '"msg":{"type":"reading"' "$HUBLOG" 2>/dev/null)
    echo "${n:-0}"
}

# Wait until HUBLOG holds at least N readings.
wait_readings() {
    for _ in $(seq 1 "$LIMIT"); do
        [ "$(hub_readings)" -ge "$1" ] && return 0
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
    if alive "$HUB1" && alive "$BME1" && wait_readings 2; then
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
    recv_before=$(hub_readings)
    kill -9 "$HUB1"
    if wait_for "supervisor: hub (pid $HUB1) was killed by signal 9" 1 &&
       wait_for 'supervisor: started hub ' 2 &&
       wait_readings $((recv_before + 2)); then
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

# 9. Health records at a 1 s interval (-i 1): every heartbeat matches the
#    events logged before it (totals of exits and restarts; for each child
#    its pid, up/down and starts), RSS values match /proc, and heartbeats
#    come about 1 s apart. supervisor_stop has the final totals.
rm -f "$SUPLOG" "$HUBLOG"
rm -f "$OUT"
$WRAP "$SUP" -i 1 "$SUPLOG" "hub=$HUB $SOCK $HUBLOG 1" "$SENSOR_CHILD" "$CRASH_CHILD" >"$OUT" 2>&1 &
SUP_PID=$!
if wait_for 'supervisor: heartbeat' 2; then
    BME1=$(pid_of bme280)
    kill -9 "$BME1"
    wait_for 'supervisor: started bme280 ' 2
    n=$(grep -c 'supervisor: heartbeat' "$OUT")
    wait_for 'supervisor: heartbeat' $((n + 2))
    HUB1=$(pid_of hub)
    sup_proc=$(awk '/^VmRSS:/ {print $2}' "/proc/$SUP_PID/status")
    stop_sup
    check=$(awk '
        function num(key, s,   m) {
            if (!match(s, "\"" key "\":-?[0-9]+")) return -1
            m = substr(s, RSTART, RLENGTH); sub(/.*:/, "", m); return m + 0
        }
        function str(key, s,   m) {
            if (!match(s, "\"" key "\":\"[a-z0-9_]*\"")) return ""
            m = substr(s, RSTART, RLENGTH); sub(/^[^:]*:"/, "", m); sub(/"$/, "", m); return m
        }
        function ts_ms(   t) {
            match($0, /"t":"[^"]*"/); t = substr($0, RSTART + 16, 12)
            return ((substr(t, 1, 2) * 60 + substr(t, 4, 2)) * 60 + substr(t, 7, 6)) * 1000
        }
        /"event":"child_start"/ { c = str("child", $0); starts[c]++; up[c] = 1; pid[c] = num("pid", $0)
                                  if (num("start", $0) > 1) restarts++ }
        /"event":"child_exit"/ { c = str("child", $0); up[c] = 0; pid[c] = 0; exits++ }
        /"event":"heartbeat"/ {
            hb++
            if (num("exits", $0) != exits || num("restarts", $0) != restarts) bad = bad " totals@" NR
            rest = $0; nkids = 0
            while (match(rest, /\{"name":"[^}]*\}/)) {
                kid = substr(rest, RSTART, RLENGTH); rest = substr(rest, RSTART + RLENGTH)
                c = str("name", kid); nkids++
                want_up = up[c] ? "true" : "false"
                if (kid !~ "\"up\":" want_up ",") bad = bad " up:" c "@" NR
                if (num("pid", kid) != pid[c] + 0) bad = bad " pid:" c "@" NR
                if (num("starts", kid) != starts[c]) bad = bad " starts:" c "@" NR
                # A child that has just exited but is not yet reaped has no
                # RSS (null) while still "up"; only the crasher is ever caught
                # like that, so the long-running children must show RSS > 0.
                if (up[c] && c != "crasher" && num("rss_kb", kid) <= 0) bad = bad " rss:" c "@" NR
                if (up[c] && c == "crasher" && kid !~ /"rss_kb":(null|[1-9][0-9]*)\}/) bad = bad " rss:" c "@" NR
                if (!up[c] && kid !~ /"rss_kb":null/) bad = bad " rss-null:" c "@" NR
                if (c == "crasher" && !up[c]) crasher_down++
                if (c == "hub") hub_rss = num("rss_kb", kid)
            }
            if (nkids != 3) bad = bad " kids@" NR
            t = ts_ms(); if (hb > 1 && (t - prev_t < 800 || t - prev_t > 1500)) bad = bad " gap@" NR
            prev_t = t; self_rss = num("rss_kb", $0)
        }
        /"event":"supervisor_stop"/ {
            stopped = 1
            if (num("exits", $0) != exits || num("restarts", $0) != restarts) bad = bad " stop-totals"
        }
        END {
            if (!stopped) bad = bad " no-stop"
            if (!crasher_down) bad = bad " crasher-never-down"
            if (starts["bme280"] != 2) bad = bad " bme280-starts"
            printf "%d %d %d%s\n", hb, self_rss, hub_rss, bad
        }' "$SUPLOG")
    read -r hb self_rss hub_rss problems <<<"$check"
    # The hub's own RSS from its last heartbeat, to compare with the supervisor's view.
    hub_self=$(grep '"event":"hub_heartbeat"' "$HUBLOG" | tail -n 1 | sed -n 's/.*"rss_kb":\([0-9]*\).*/\1/p')
    if [ "$hb" -ge 4 ] && [ -z "$problems" ] && [ "$SUP_STATUS" = 0 ] &&
       [ -n "$sup_proc" ] && [ $((self_rss * 2)) -gt "$sup_proc" ] && [ "$self_rss" -lt $((sup_proc * 2)) ] &&
       [ -n "$hub_self" ] && [ $((hub_rss * 2)) -gt "$hub_self" ] && [ "$hub_rss" -lt $((hub_self * 2)) ] &&
       grep -q "\"name\":\"hub\",\"pid\":$HUB1,\"up\":true" "$SUPLOG"; then
        ok "supervisor heartbeat records: liveness, starts, totals, RSS, 1 s interval"
    else
        bad "supervisor heartbeats (exit=$SUP_STATUS, heartbeats=$hb, self rss=$self_rss vs $sup_proc, hub rss=$hub_rss vs $hub_self, problems: $problems)"
        cat "$SUPLOG"
    fi
else
    bad "no supervisor heartbeat"
    [ -n "$SUP_PID" ] && stop_sup
fi

# 10. Bad -i values exit 1 without starting anything.
bad_iv=0
for iv in 0 -5 abc 86401; do
    $WRAP "$SUP" -i "$iv" "$TMP/x.log" "a=/bin/true" >"$OUT" 2>&1
    [ $? = 1 ] && grep -q -- '-i wants seconds from 1 to 86400' "$OUT" &&
        ! grep -q 'supervisor: started' "$OUT" || bad_iv=1
done
$WRAP "$SUP" -i >"$OUT" 2>&1
[ $? = 1 ] || bad_iv=1
if [ "$bad_iv" = 0 ]; then
    ok "bad -i values: exit 1, nothing started"
else
    bad "bad -i value accepted"
fi

# Number of pipe fds a process holds (below 1000: valgrind keeps its own
# pipes above that).
pipes() {
    local n=0 fd
    for fd in /proc/"$1"/fd/*; do
        [ "${fd##*/}" -lt 1000 ] 2>/dev/null || continue
        case $(readlink "$fd" 2>/dev/null) in pipe:*) n=$((n + 1)) ;; esac
    done
    echo "$n"
}

# Like start_sup, with supervisor options first: start_sup_opts N "OPTS" CHILD...
start_sup_opts() {
    local n=$1 opts=$2
    shift 2
    rm -f "$OUT"
    # shellcheck disable=SC2086 # options split on purpose
    $WRAP "$SUP" $opts "$SUPLOG" "$@" >"$OUT" 2>&1 &
    SUP_PID=$!
    wait_for 'supervisor: started ' "$n"
}

# 11. A healthy hub is never killed by the watchdog (timeout 2 s, so its
#     "alive" lines must keep coming), only the hub gets the pipe and
#     RT_WATCHDOG_FD, and the supervisor holds exactly one pipe.
rm -f "$SUPLOG" "$HUBLOG"
if start_sup_opts 2 "-w 2 -g 3" "$HUB_CHILD" "$SENSOR_CHILD"; then
    HUB1=$(pid_of hub)
    BME1=$(pid_of bme280)
    sleep 6
    sup_pipes=$(pipes "$SUP_PID")
    hub_fd3=$(readlink "/proc/$HUB1/fd/3")
    bme_pipes=$(pipes "$BME1")
    hub_env=$(tr '\0' '\n' <"/proc/$HUB1/environ" | grep -c '^RT_WATCHDOG_FD=3$')
    bme_env=$(tr '\0' '\n' <"/proc/$BME1/environ" | grep -c '^RT_WATCHDOG_FD=')
    stop_sup
    if ! grep -q 'watchdog: killing' "$OUT" && [ "$(pid_of hub)" = "$HUB1" ] &&
       [ "$sup_pipes" = 1 ] && [ "${hub_fd3#pipe:}" != "$hub_fd3" ] && [ "$bme_pipes" = 0 ] &&
       [ "$hub_env" = 1 ] && [ "$bme_env" = 0 ] && [ "$SUP_STATUS" = 0 ]; then
        ok "healthy hub not killed; only the hub gets the watchdog pipe"
    else
        bad "healthy hub (exit=$SUP_STATUS, sup pipes=$sup_pipes, hub fd3=$hub_fd3, bme280 pipes=$bme_pipes, env hub=$hub_env bme280=$bme_env)"
    fi
else
    bad "supervisor did not start its children"
fi

# 12. Hung hub (SIGSTOP): killed after ~2 s of silence, restarted, and
#     readings resume. The supervisor still holds exactly one pipe.
rm -f "$SUPLOG" "$HUBLOG"
if start_sup_opts 2 "-w 2 -g 3" "$HUB_CHILD" "$SENSOR_CHILD" && wait_readings 1; then
    HUB1=$(pid_of hub)
    kill -STOP "$HUB1"
    if wait_for "supervisor: watchdog: killing hub (pid $HUB1): silent" 1 &&
       wait_for "supervisor: hub (pid $HUB1) was killed by signal 9" 1 &&
       wait_for 'supervisor: started hub ' 2; then
        recv_before=$(hub_readings)
        wait_readings $((recv_before + 2))
        HUB2=$(pid_of hub)
        sup_pipes=$(pipes "$SUP_PID")
        stop_sup
        quiet=$(sed -n 's/.*"event":"watchdog_kill","child":"hub".*"reason":"silent","quiet_ms":\([0-9]*\).*/\1/p' "$SUPLOG")
        if [ "$HUB2" != "$HUB1" ] && [ "$(hub_readings)" -ge $((recv_before + 2)) ] &&
           [ -n "$quiet" ] && [ "$quiet" -ge 2000 ] && [ "$quiet" -lt 4000 ] &&
           [ "$sup_pipes" = 1 ] && [ "$SUP_STATUS" = 0 ]; then
            ok "hung hub killed by watchdog and restarted; readings resume"
        else
            bad "hung hub restart (exit=$SUP_STATUS, quiet=$quiet, pipes=$sup_pipes)"
        fi
    else
        bad "hung hub not killed"
        stop_sup
    fi
else
    bad "supervisor did not start its children"
fi

# 13. Hung sensor (SIGSTOP): the hub reports it missing after 5 s, the
#     supervisor kills and restarts it, and the hub reports it back.
rm -f "$SUPLOG" "$HUBLOG"
if start_sup_opts 2 "-w 3 -g 5" "$HUB_CHILD" "$SENSOR_CHILD" && wait_readings 1; then
    BME1=$(pid_of bme280)
    kill -STOP "$BME1"
    if wait_for 'hub: bme280 missing' 1 $((LIMIT + 80)) &&
       wait_for "supervisor: watchdog: killing bme280 (pid $BME1): missing" 1 &&
       wait_for "supervisor: bme280 (pid $BME1) was killed by signal 9" 1 &&
       wait_for 'supervisor: started bme280 ' 2 &&
       wait_for 'hub: bme280 back after' 1 && wait_for 'supervisor: watchdog: hub reports bme280 back' 1; then
        stop_sup
        if [ "$SUP_STATUS" = 0 ] && ! grep -q 'watchdog: killing hub' "$OUT" &&
           grep -q '"event":"watchdog_kill","child":"bme280",.*"reason":"missing"' "$SUPLOG"; then
            ok "hung sensor reported by hub, killed and restarted"
        else
            bad "hung sensor (exit=$SUP_STATUS)"
        fi
    else
        bad "hung sensor not handled"
        stop_sup
    fi
else
    bad "supervisor did not start its children"
fi

# 14. A hub that never reports (here a program that ignores the pipe) is
#     killed when the startup grace (2 s) runs out, every time it starts.
rm -f "$SUPLOG"
if start_sup_opts 1 "-w 1 -g 2" "hub=/bin/sleep 1000" &&
   wait_for 'supervisor: watchdog: killing hub (pid [0-9]*): no report since start' 2 $((LIMIT + 60)); then
    stop_sup
    n=$(grep -c '"event":"watchdog_kill","child":"hub",.*"reason":"no report since start","quiet_ms":[2-3][0-9][0-9][0-9]}' "$SUPLOG")
    if [ "$n" -ge 2 ] && [ "$SUP_STATUS" = 0 ]; then
        ok "silent new hub killed after startup grace"
    else
        bad "startup grace (exit=$SUP_STATUS, kills with quiet 2-4 s: $n)"
    fi
else
    bad "silent new hub not killed"
    [ -n "$SUP_PID" ] && stop_sup
fi

# 15. Watchdog line handling, with a scripted hub: a "missing" for a sensor
#     up under 5 s is kept for later, and the "back" right after cancels it
#     (so exactly one kill below); unknown children, the hub itself and
#     unknown lines are ignored; a "missing" for a sensor up over 5 s kills
#     it. The scripted hub, sending "alive" every 0.5 s, is
#     never killed.
cat >"$TMP/fakehub.sh" <<'EOF'
echo alive >&3
echo "missing bme280" >&3
echo "missing nosuch" >&3
echo "missing hub" >&3
echo "bogus" >&3
echo "back bme280" >&3
i=0
while [ $i -lt 14 ]; do echo alive >&3; sleep 0.5; i=$((i + 1)); done
echo "missing bme280" >&3
while :; do echo alive >&3; sleep 0.5; done
EOF
rm -f "$SUPLOG"
if start_sup_opts 2 "-w 2 -g 3" "hub=/bin/bash $TMP/fakehub.sh" "bme280=$FAKE $TMP/none.sock 1000000 1000"; then
    BME1=$(pid_of bme280)
    if wait_for "supervisor: watchdog: killing bme280 (pid $BME1): missing" 1 $((LIMIT + 100)) &&
       wait_for 'supervisor: started bme280 ' 2; then
        stop_sup
        if grep -q 'supervisor: watchdog: bme280 missing, but up only [0-9]* ms; killing at 5000 ms unless it is reported back' "$OUT" &&
           grep -q 'supervisor: watchdog: hub reports nosuch missing, but no such child' "$OUT" &&
           grep -q 'supervisor: watchdog: hub reports hub missing, but no such child' "$OUT" &&
           grep -q 'supervisor: watchdog: unknown line from hub: bogus' "$OUT" &&
           grep -q 'supervisor: watchdog: hub reports bme280 back' "$OUT" &&
           [ "$(grep -c 'watchdog: killing' "$OUT")" = 1 ] && [ "$SUP_STATUS" = 0 ]; then
            ok "watchdog line handling: early, unknown, self, bogus, back, missing"
        else
            bad "watchdog line handling (exit=$SUP_STATUS)"
        fi
    else
        bad "scripted missing report not acted on"
        stop_sup
    fi
else
    bad "supervisor did not start its children"
fi

# 16. Bad -w and -g values exit 1 without starting anything.
bad_wg=0
for opt in -w -g; do
    for v in 0 abc 86401; do
        $WRAP "$SUP" "$opt" "$v" "$TMP/x.log" "a=/bin/true" >"$OUT" 2>&1
        [ $? = 1 ] && grep -q -- "$opt wants seconds from 1 to 86400" "$OUT" &&
            ! grep -q 'supervisor: started' "$OUT" || bad_wg=1
    done
done
if [ "$bad_wg" = 0 ]; then
    ok "bad -w and -g values: exit 1, nothing started"
else
    bad "bad -w or -g value accepted"
fi

# 17. A sensor that starts but never sends anything: the hub reports it
#     missing after its 10 s startup grace, late enough that the supervisor
#     (which ignores sensors up less than 5 s) kills and restarts it.
SILENT=$TMP/silent.sh
printf '#!/bin/sh\nexec sleep 1000\n' >"$SILENT"
chmod 755 "$SILENT"
rm -f "$SUPLOG" "$HUBLOG"
if start_sup_opts 3 "-w 3 -g 5" "$HUB_CHILD" "$SENSOR_CHILD" "veml7700=$SILENT"; then
    SIL1=$(pid_of veml7700)
    if wait_for 'hub: veml7700 missing: nothing heard since the hub started' 1 $((LIMIT + 150)) &&
       wait_for "supervisor: watchdog: killing veml7700 (pid $SIL1): missing" 1 &&
       wait_for 'supervisor: started veml7700 ' 2 $((LIMIT + 30)); then
        stop_sup
        if [ "$SUP_STATUS" = 0 ] && ! alive "$SIL1" &&
           ! grep -q 'veml7700 missing, but up only' "$OUT" &&
           ! grep -q 'watchdog: killing \(hub\|bme280\)' "$OUT" &&
           grep -q '"event":"watchdog_kill","child":"veml7700",.*"reason":"missing"' "$SUPLOG" &&
           grep -q '"event":"sensor_missing","sensor":"veml7700","quiet_ms":[0-9]*,"seen":false' "$HUBLOG"; then
            ok "silent sensor: reported after startup grace, killed and restarted"
        else
            bad "silent sensor (exit=$SUP_STATUS)"
        fi
    else
        bad "silent sensor not reported or not killed"
        stop_sup
    fi
else
    bad "supervisor did not start its children"
fi

# 18. The late-start gap, with the real hub: veml7700 fails its first three
#     starts (backoff 1, 2, 4 s), so it starts about 7 s after the hub, then
#     never sends anything. The hub reports it once, at its 10 s grace,
#     while it is up only about 3 s; the supervisor keeps the report and
#     kills it once it has been up 5 s.
LATE=$TMP/late.sh
cat >"$LATE" <<EOF
#!/bin/sh
n=\$(cat "$TMP/late.count" 2>/dev/null || echo 0)
echo \$((n + 1)) >"$TMP/late.count"
[ "\$n" -lt 3 ] && exit 1
exec sleep 1000
EOF
chmod 755 "$LATE"
rm -f "$SUPLOG" "$HUBLOG" "$TMP/late.count"
if start_sup_opts 3 "-w 3 -g 5" "$HUB_CHILD" "$SENSOR_CHILD" "veml7700=$LATE"; then
    if wait_for 'supervisor: started veml7700 ' 4 $((LIMIT + 150)) &&
       wait_for 'hub: veml7700 missing: nothing heard since the hub started' 1 $((LIMIT + 100)) &&
       wait_for 'supervisor: watchdog: killing veml7700 ' 1 $((LIMIT + 80)); then
        LATE_PID=$(sed -n 's/^supervisor: started veml7700 (pid \([0-9]*\))$/\1/p' "$OUT" | sed -n 4p)
        stop_sup
        up=$(sed -n 's/.*"event":"watchdog_kill","child":"veml7700",.*"quiet_ms":\([0-9]*\).*/\1/p' "$SUPLOG" | head -n 1)
        if [ "$SUP_STATUS" = 0 ] &&
           grep -q "supervisor: watchdog: veml7700 missing, but up only [0-9]* ms; killing at 5000 ms" "$OUT" &&
           grep -q "supervisor: watchdog: killing veml7700 (pid $LATE_PID): missing" "$OUT" &&
           [ -n "$up" ] && [ "$up" -ge 5000 ] && [ "$up" -lt 7000 ] &&
           ! grep -q 'watchdog: killing \(hub\|bme280\)' "$OUT"; then
            ok "late-starting silent sensor: early report kept, killed at ${up} ms up"
        else
            bad "late-starting silent sensor (exit=$SUP_STATUS up=$up pid=$LATE_PID)"
        fi
    else
        bad "late-starting silent sensor never killed"
        stop_sup
    fi
else
    bad "supervisor did not start its children"
fi

# 19. Scripted hub: "missing bme280" once, while bme280 is up about 1 s, and
#     never "back". bme280 is killed once, when its uptime reaches 5 s (not
#     before: timed here from its start, not taken from the kill record),
#     and its restart is left alone.
cat >"$TMP/fakehub19.sh" <<'EOF'
echo alive >&3
sleep 1
echo "missing bme280" >&3
while :; do echo alive >&3; sleep 0.5; done
EOF
rm -f "$SUPLOG"
if start_sup_opts 2 "-w 2 -g 3" "hub=/bin/bash $TMP/fakehub19.sh" "bme280=$FAKE $TMP/none.sock 1000000 1000"; then
    t0=$(date +%s%N)
    BME1=$(pid_of bme280)
    if wait_for "supervisor: watchdog: killing bme280 (pid $BME1): missing" 1 $((LIMIT + 100)) &&
       kill_ms=$(( ($(date +%s%N) - t0) / 1000000 )) &&
       wait_for 'supervisor: started bme280 ' 2; then
        sleep 6 # the restarted bme280 passes 5 s up: no second kill
        stop_sup
        up=$(sed -n 's/.*"event":"watchdog_kill","child":"bme280",.*"quiet_ms":\([0-9]*\).*/\1/p' "$SUPLOG")
        if [ "$SUP_STATUS" = 0 ] && [ "$(grep -c 'watchdog: killing' "$OUT")" = 1 ] &&
           [ -n "$up" ] && [ "$up" -ge 5000 ] && [ "$up" -lt 6500 ] && [ "$kill_ms" -ge 4500 ]; then
            ok "early report without back: killed once, at ${up} ms up (seen ${kill_ms} ms after start)"
        else
            bad "early report kept (exit=$SUP_STATUS up=$up seen=${kill_ms:-} ms kills=$(grep -c 'watchdog: killing' "$OUT"))"
        fi
    else
        bad "early report never acted on"
        stop_sup
    fi
else
    bad "supervisor did not start its children"
fi

# 20. Scripted hub reports bme280 missing while it is young, then exits; the
#     next hub never says "back" (it never flagged bme280). The dead hub's
#     report is dropped: bme280 is not killed.
cat >"$TMP/fakehub20.sh" <<EOF
if [ ! -e "$TMP/hub20.ran" ]; then
    : >"$TMP/hub20.ran"
    echo alive >&3
    sleep 1
    echo "missing bme280" >&3
    sleep 0.5
    exit 1
fi
while :; do echo alive >&3; sleep 0.5; done
EOF
rm -f "$SUPLOG" "$TMP/hub20.ran"
if start_sup_opts 2 "-w 2 -g 3" "hub=/bin/bash $TMP/fakehub20.sh" "bme280=$FAKE $TMP/none.sock 1000000 1000"; then
    BME1=$(pid_of bme280)
    if wait_for 'supervisor: watchdog: bme280 missing, but up only' 1 $((LIMIT + 50)) &&
       wait_for 'supervisor: started hub ' 2 $((LIMIT + 50)); then
        sleep 6 # past bme280's 5 s mark
        stop_sup
        if [ "$SUP_STATUS" = 0 ] && ! grep -q 'watchdog: killing' "$OUT" &&
           [ "$(pid_of bme280)" = "$BME1" ]; then
            ok "report from a hub that exited is dropped: sensor not killed"
        else
            bad "stale report acted on (exit=$SUP_STATUS)"
        fi
    else
        bad "scripted hub did not report or restart"
        stop_sup
    fi
else
    bad "supervisor did not start its children"
fi

# 21. Scripted hub: "missing bme280" while it is young, then "back bme280",
#     then only "alive". The back cancels the kept report: bme280 is not
#     killed, even past its 5 s mark.
cat >"$TMP/fakehub21.sh" <<'EOF'
echo alive >&3
sleep 1
echo "missing bme280" >&3
sleep 1
echo "back bme280" >&3
while :; do echo alive >&3; sleep 0.5; done
EOF
rm -f "$SUPLOG"
if start_sup_opts 2 "-w 2 -g 3" "hub=/bin/bash $TMP/fakehub21.sh" "bme280=$FAKE $TMP/none.sock 1000000 1000"; then
    BME1=$(pid_of bme280)
    if wait_for 'supervisor: watchdog: hub reports bme280 back' 1 $((LIMIT + 50)); then
        sleep 5 # past bme280's 5 s mark
        stop_sup
        if [ "$SUP_STATUS" = 0 ] && ! grep -q 'watchdog: killing' "$OUT" &&
           grep -q 'supervisor: watchdog: bme280 missing, but up only' "$OUT" &&
           [ "$(pid_of bme280)" = "$BME1" ]; then
            ok "back cancels a kept report: sensor not killed"
        else
            bad "back did not cancel the kept report (exit=$SUP_STATUS)"
        fi
    else
        bad "scripted hub did not report back"
        stop_sup
    fi
else
    bad "supervisor did not start its children"
fi

# 22. The hub crashes while logging, three times, with a sensor sending a
#     reading every 20 ms. Each time the hub is frozen (SIGSTOP), a torn
#     half-record is appended to its log (as a write cut off by the crash),
#     and it is killed (SIGKILL); the supervisor restarts it. Each restart
#     must cut exactly the torn bytes (kept in <log>.tail, in order) and
#     log it; readings resume after every restart, never duplicated or out
#     of order; and rtlogcat finds the final log all valid, with seq
#     unbroken across the four hub runs. Then a clean stop.
LOGCAT_BIN=$(dirname "$SUP")/rtlogcat
rm -f "$SUPLOG" "$HUBLOG" "$HUBLOG.tail" "$TMP/tears"
FAST_SENSOR="bme280=$FAKE $SOCK 1000000 20"
crash_ok=1
if [ ! -x "$LOGCAT_BIN" ]; then
    bad "hub crash recovery: $LOGCAT_BIN not built"
elif start_sup 2 "$HUB_CHILD" "$FAST_SENSOR" && wait_readings 20; then
    for crash in 1 2 3; do
        HUBP=$(pid_of hub)
        kill -STOP "$HUBP"
        next=$(tail -n 1 "$HUBLOG" | awk '{ print $3 + 1 }')
        # A record header claiming 176 bytes, cut off after 50 of them.
        tear=$(printf 'RT1 0badc0de %s 176 {"rx":"2026-12-06T12:00:00.000Z","msg":{"type":"rea' "$next")
        printf '%s' "$tear" >>"$HUBLOG"
        printf '%s' "$tear" >>"$TMP/tears"
        kill -9 "$HUBP"
        kill -CONT "$HUBP" 2>/dev/null
        if ! wait_for "supervisor: hub (pid $HUBP) was killed by signal 9" 1 ||
           ! wait_for 'supervisor: started hub ' $((crash + 1)) $((LIMIT + 100)) ||
           ! wait_for 'hub: log recovered: cut ' "$crash" $((LIMIT + 50)); then
            crash_ok=0
            break
        fi
        before=$(hub_readings)
        wait_readings $((before + 10)) || crash_ok=0 # readings resume
    done
    stop_sup
    cuts=$(sed -n 's/^hub: log recovered: cut \([0-9]*\) bytes after record [0-9]*, saved to .*/\1/p' "$OUT" | tr '\n' ' ')
    tearlen=${#tear}
    rec_events=$(grep -c '"event":"log_recovered"' "$HUBLOG")
    starts=$(grep -c '"event":"hub_start"' "$HUBLOG")
    sensor_seqs=$(sed -n 's/.*"msg":{"type":"reading","seq":\([0-9]*\),.*/\1/p' "$HUBLOG")
    ordered=$(awk 'NR > 1 && $1 <= prev { bad = 1 } { prev = $1 } END { print bad ? "no" : "yes" }' <<<"$sensor_seqs")
    after_last=$(awk '/"event":"hub_start"/ { n = 0; next } /"type":"reading"/ { n++ } END { print n + 0 }' "$HUBLOG")
    "$LOGCAT_BIN" "$HUBLOG" >"$TMP/logcat.out" 2>&1
    logcat_st=$?
    if [ "$crash_ok" = 1 ] && [ "$SUP_STATUS" = 0 ] &&
       [ "$cuts" = "$tearlen $tearlen $tearlen " ] && [ "$rec_events" = 3 ] && [ "$starts" = 4 ] &&
       cmp -s "$HUBLOG.tail" "$TMP/tears" && ! grep -q '0badc0de' "$HUBLOG" &&
       [ "$ordered" = yes ] && [ "$after_last" -ge 10 ] &&
       [ "$logcat_st" = 0 ] && grep -q '^TOTAL files=1 .* damaged_regions=0 damaged_bytes=0 seq_breaks=0 OK$' "$TMP/logcat.out" &&
       tail -n 1 "$HUBLOG" | grep -q '"event":"hub_stop"'; then
        ok "hub killed mid-log 3 times: each torn record cut and kept, readings resume in order, log valid"
    else
        bad "hub crash recovery (crashes ok=$crash_ok exit=$SUP_STATUS cuts=[$cuts] want $tearlen x3 recovered=$rec_events starts=$starts ordered=$ordered after_last=$after_last rtlogcat=$logcat_st)"
        cat "$TMP/logcat.out"
    fi
else
    bad "supervisor did not start the hub and sensor"
    [ -n "$SUP_PID" ] && stop_sup
fi

echo "passed=$pass failed=$fail"
[ "$fail" = 0 ]
