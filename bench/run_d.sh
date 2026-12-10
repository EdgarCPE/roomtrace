#!/usr/bin/env bash
# run_d.sh - Mechanism D benchmark: periodic fsync (hub policy) vs fsync per record.
#
# Builds bench/d_fsync against the unchanged src/rtlog.c, then runs both
# policies on the same two workloads, REPS times each, alternating policies:
#   paced  10 records/s for 60 s (600 records): latency and CPU at a steady rate
#   max    2,000 records as fast as possible:     throughput
# Writes its log files only under DATA_DIR (default $HOME/rt-bench-data/d),
# never under /var/lib/roomtrace, and deletes each one after its run.
#
# Usage (from the repo root): bash bench/run_d.sh [OUT_CSV]
# Env: REPS (default 3), DATA_DIR, CC (default gcc)
set -euo pipefail

REPS=${REPS:-3}
DATA_DIR=${DATA_DIR:-$HOME/rt-bench-data/d}
CC=${CC:-gcc}
OUT=${1:-bench/results/d_fsync_$(hostname)_$(date -u +%Y%m%dT%H%M%SZ).csv}
BIN=$(mktemp -d)/d_fsync

case $(realpath -m "$DATA_DIR") in
    /var/lib/roomtrace*) echo "refusing to write under /var/lib/roomtrace" >&2; exit 2 ;;
esac
[ -f src/rtlog.c ] || { echo "run from the repo root" >&2; exit 2; }

mkdir -p "$DATA_DIR" "$(dirname "$OUT")"
$CC -std=c17 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Werror -O1 -Isrc -Iinclude \
    bench/d_fsync.c src/rtlog.c -o "$BIN"

{
    echo "# host: $(uname -a)"
    echo "# date_utc: $(date -u +%Y-%m-%dT%H:%M:%SZ)"
    echo "# git: $(git rev-parse --short HEAD 2>/dev/null || echo unknown)"
    echo "# data_dir: $DATA_DIR on $(df -T "$DATA_DIR" | awk 'NR==2 {print $1, $2}')"
    echo "# roomtrace.service: $(systemctl is-active roomtrace 2>/dev/null || echo unknown)"
    echo "workload,rep,$("$BIN" --header)"
} >"$OUT"

run() { # workload rep policy rate count
    local f="$DATA_DIR/bench_$1_$2_$3.log"
    rm -f "$f" "$f.tail"
    echo "workload=$1 rep=$2 policy=$3 ..." >&2
    echo "$1,$2,$("$BIN" "$3" "$4" "$5" "$f")" >>"$OUT"
    rm -f "$f" "$f.tail"
}

for rep in $(seq "$REPS"); do
    # Alternate which policy goes first so drift in the card's state is not
    # always charged to the same policy.
    if [ $((rep % 2)) -eq 1 ]; then order="periodic record"; else order="record periodic"; fi
    for p in $order; do run paced "$rep" "$p" 10 600; done
    for p in $order; do run max "$rep" "$p" 0 2000; done
done
rm -f "$BIN"
echo "results: $OUT" >&2
cat "$OUT"
