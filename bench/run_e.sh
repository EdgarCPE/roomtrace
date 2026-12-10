#!/usr/bin/env bash
# run_e.sh - Mechanism E experiment: two sensor processes (the shipped design)
# vs one process reading both sensors (bench/combined_sensors.c).
#
# Everything runs against a private hub (built from the unchanged src/hub.c)
# with its own socket and log in a fresh /tmp directory, on the test suite's
# mock I2C bus. It never touches /dev/i2c-1, /var/lib/roomtrace, the service's
# socket or its processes, and runs no supervisor, so a failure is never
# repaired: the experiment measures only how far a failure spreads.
#
# Configurations (same drivers, same messages, same rates):
#   separate  src/rt_light.c and src/rt_climate.c as two processes
#   combined  bench/combined_sensors.c, one process, one loop
# Faults, injected in the VEML7700 (light) read path only (bench/fault_i2c.c):
#   crash     abort() inside the light read
#   hang      the light read blocks for FAULT_S seconds, then resumes
# Each run: WARM_S warm-up, BASE_S baseline (CPU and RSS measured), FAULT_S
# fault, POST_S after. Readings are counted from the private hub's log.
#
# Usage (from the repo root, on Linux): bash bench/run_e.sh [OUT_CSV]
# Env: REPS (default 2), BASE_S (120), FAULT_S (30), POST_S (15), WARM_S (5), CC (gcc)
set -euo pipefail

REPS=${REPS:-2}
BASE_S=${BASE_S:-120}
FAULT_S=${FAULT_S:-30}
POST_S=${POST_S:-15}
WARM_S=${WARM_S:-5}
CC=${CC:-gcc}
OUT=${1:-bench/results/e_isolation_$(hostname)_$(date -u +%Y%m%dT%H%M%SZ).csv}

[ -f src/hub.c ] || { echo "run from the repo root" >&2; exit 2; }
[ -r /proc/self/status ] || { echo "needs Linux /proc (run on the Pi)" >&2; exit 2; }
command -v python3 >/dev/null || { echo "needs python3" >&2; exit 2; }

B=$(mktemp -d /tmp/rtbench-bin.XXXXXX)
CF="-std=c17 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Werror -g -O1 -Iinclude"
SCF="$CF -D_DEFAULT_SOURCE -Isrc -Itests"
COMMON="src/util.c src/loop.c src/sender.c src/health.c bench/fault_i2c.c tests/mock_sensors.c"
$CC $CF -Ithird_party/cjson src/hub.c src/rtlog.c src/rss.c third_party/cjson/cJSON.c -o "$B/hub" -lm
$CC $SCF src/rt_light.c src/veml7700.c $COMMON -o "$B/light" -lm
$CC $SCF src/rt_climate.c src/bme280.c $COMMON -o "$B/climate" -lm
$CC $SCF bench/combined_sensors.c src/veml7700.c src/bme280.c $COMMON -o "$B/combined" -lm

mkdir -p "$(dirname "$OUT")"
{
    echo "# host: $(uname -a)"
    echo "# date_utc: $(date -u +%Y-%m-%dT%H:%M:%SZ)"
    echo "# git: $(git rev-parse --short HEAD 2>/dev/null || echo unknown)"
    echo "# roomtrace.service: $(systemctl is-active roomtrace 2>/dev/null || echo unknown)"
    echo "# base_s=$BASE_S fault_s=$FAULT_S post_s=$POST_S clk_tck=$(getconf CLK_TCK)"
    echo "config,fault,rep,procs,rss_kb_total,cpu_ms_baseline,cpu_pct_baseline,cpu_source,light_base,bme_cycles_base,light_fault,bme_cycles_fault,bme_cycles_expected_fault,bme_max_gap_s_fault,light_post,bme_cycles_post,hub_missing_light,hub_missing_bme,procs_alive_end"
} >"$OUT"

ulimit -c 0   # the crash fault must not leave core files

# CPU time used so far by pid, in ns: schedstat (ns) if present, else utime+stime ticks.
cpu_ns() {
    if [ -r "/proc/$1/schedstat" ]; then
        awk '{print $1}' "/proc/$1/schedstat"
    else
        awk -v t="$(getconf CLK_TCK)" '{printf "%d\n", ($14 + $15) * 1000000000 / t}' "/proc/$1/stat"
    fi
}
cpu_src() { [ -r "/proc/$1/schedstat" ] && echo schedstat || echo stat_ticks; }
rss_kb() { awk '/^VmRSS:/ {print $2}' "/proc/$1/status"; }
now() { date +%s.%N; }

run() { # config fault rep
    local cfg=$1 fault=$2 rep=$3
    local D
    D=$(mktemp -d /tmp/rtbench.XXXXXX)
    local SOCK=$D/hub.sock LOG=$D/hub.log FAULT=$D/fault pids=()
    "$B/hub" "$SOCK" "$LOG" >"$D/hub.out" 2>&1 &
    local hub=$!
    for _ in $(seq 50); do [ -S "$SOCK" ] && break; sleep 0.1; done
    [ -S "$SOCK" ] || { echo "hub did not start" >&2; exit 1; }
    if [ "$cfg" = separate ]; then
        RT_BENCH_FAULT=$FAULT "$B/light" --sock "$SOCK" >"$D/light.out" 2>&1 & pids+=($!)
        RT_BENCH_FAULT=$FAULT "$B/climate" --sock "$SOCK" >"$D/climate.out" 2>&1 & pids+=($!)
    else
        RT_BENCH_FAULT=$FAULT "$B/combined" --sock "$SOCK" >"$D/combined.out" 2>&1 & pids+=($!)
    fi
    echo "config=$cfg fault=$fault rep=$rep (about $((WARM_S + BASE_S + FAULT_S + POST_S)) s)" >&2
    sleep "$WARM_S"

    local c0=0 c1=0 rss=0 p
    for p in "${pids[@]}"; do c0=$((c0 + $(cpu_ns "$p"))); done
    local tb0 tb1 tf0 tf1 tend
    tb0=$(now)
    sleep "$BASE_S"
    for p in "${pids[@]}"; do c1=$((c1 + $(cpu_ns "$p"))); rss=$((rss + $(rss_kb "$p"))); done
    tb1=$(now)

    echo "$fault" >"$FAULT.new" && mv "$FAULT.new" "$FAULT"
    tf0=$(now)
    sleep "$FAULT_S"
    rm -f "$FAULT"
    tf1=$(now)
    sleep "$POST_S"
    tend=$(now)

    local alive=0
    for p in "${pids[@]}"; do kill -0 "$p" 2>/dev/null && alive=$((alive + 1)); done
    for p in "${pids[@]}"; do kill "$p" 2>/dev/null || true; done
    for p in "${pids[@]}"; do wait "$p" 2>/dev/null || true; done
    kill "$hub"; wait "$hub" || true

    local counts
    counts=$(python3 -I - "$LOG" "$tb0" "$tb1" "$tf0" "$tf1" "$tend" <<'EOF'
import json, sys
from datetime import datetime, timezone
log, tb0, tb1, tf0, tf1, tend = sys.argv[1], *map(float, sys.argv[2:])
def ts(s): return datetime.strptime(s, "%Y-%m-%dT%H:%M:%S.%fZ").replace(tzinfo=timezone.utc).timestamp()
light = []; bme = []; missing = {"veml7700": 0, "bme280": 0}
for line in open(log, "rb"):
    o = json.loads(line.split(b" ", 4)[4])
    m = o.get("msg")
    if m and m["type"] == "reading":
        t = ts(m["timestamp"])
        if m["sensor"] == "veml7700": light.append(t)
        elif m["measurement"] == "temperature": bme.append(t)
    elif o.get("event") == "sensor_missing" and tf0 <= ts(o["rx"]) <= tend:
        missing[o["sensor"]] += 1
n = lambda v, a, b: sum(1 for t in v if a <= t < b)
pts = [tf0] + [t for t in bme if tf0 <= t < tf1] + [tf1]
gap = max(b - a for a, b in zip(pts, pts[1:]))
print(",".join(str(x) for x in (
    n(light, tb0, tb1), n(bme, tb0, tb1), n(light, tf0, tf1), n(bme, tf0, tf1),
    int((tf1 - tf0) // 10), round(gap, 1), n(light, tf1, tend), n(bme, tf1, tend),
    missing["veml7700"], missing["bme280"])))
EOF
)
    local cpu_ms cpu_pct
    cpu_ms=$(awk -v a="$c0" -v b="$c1" 'BEGIN {printf "%.1f", (b - a) / 1e6}')
    cpu_pct=$(awk -v ms="$cpu_ms" -v s0="$tb0" -v s1="$tb1" 'BEGIN {printf "%.4f", ms / 10 / (s1 - s0)}')
    echo "$cfg,$fault,$rep,${#pids[@]},$rss,$cpu_ms,$cpu_pct,$(cpu_src $$),$counts,$alive" >>"$OUT"
    rm -rf "$D"
}

for rep in $(seq "$REPS"); do
    for fault in crash hang; do
        for cfg in separate combined; do run "$cfg" "$fault" "$rep"; done
    done
done
rm -rf "$B"
echo "results: $OUT" >&2
cat "$OUT"
