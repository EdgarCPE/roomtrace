# Mechanism comparison experiments (D and E)

Written by Claude Code in Leen's session (`transcripts/leen/25a24643-…jsonl`) at her request. Leen runs the experiments on the Pi.

Benchmark code only. Nothing here is built by `make`, installed by `deploy/`,
or linked into the product. `src/`, `tests/` and the Makefile are unchanged.
The benchmarks reuse them by compiling the production sources directly.

| File | Purpose |
|---|---|
| `d_fsync.c` | D: writes records through the unchanged `src/rtlog.c` with either the hub's periodic fsync or fsync after every record |
| `run_d.sh` | D: builds `d_fsync` and runs both policies on two workloads, `REPS` times |
| `combined_sensors.c` | E: the single-process alternative, with both sensors in one loop, built from the same drivers, health, sender and ticker as `src/rt_light.c` and `src/rt_climate.c` |
| `fault_i2c.c` | E: the test suite's mock I2C bus (`tests/mock_i2c.c`, included unchanged) plus a crash or hang switch on light-sensor reads only |
| `run_e.sh` | E: runs both configurations against a private hub, measures CPU and RSS, injects each fault, and counts the other sensor's readings |
| `results/` | CSV output, one file per run of a script |

## Mechanism D: periodic fsync vs per-record fsync

**Question.** What does the hub's policy (fsync at most once a second) buy
over fsync after every record, and what does it cost?

**Method.** The same writer (`rt_log_append`, `rt_log_sync` from `src/rtlog.c`)
and the same 180-byte reading payload are used under both policies. The
periodic policy copies `hub.c`: sync when dirty and at least
`RT_LOG_SYNC_INTERVAL_MS` (1000 ms) since the last sync, checked after each
record and while idle. Two workloads:

- **paced**: 10 records/s for 60 s (600 records). That is 7–8 times the real
  rate of about 1.3 records/s, so a 60 s run has enough samples.
- **max**: 2,000 records as fast as possible (throughput).

Each workload runs `REPS` times (default 3), alternating which policy goes
first. Per run the benchmark reports:

- **block latency**: how long the writer was stuck on each record, i.e. how long the hub could not read its socket
- **durable latency**: from the append until the fsync that covers the record
- **throughput**: records per second
- **fsync count**
- **CPU**: user and system time from `getrusage`, and CPU % of wall time

**Must run on the Pi**, on the SD card. macOS `fsync()` does not flush to the
storage device (that needs `F_FULLFSYNC`), so Mac numbers say nothing about D.

## Mechanism E: separate processes vs one process

**Question.** What does process isolation cost in memory and CPU, and how far
does one sensor's failure spread?

**Method.** Both configurations send identical messages at identical rates to
a private hub, built from the unchanged `src/hub.c`, with its own socket and
log under `/tmp/rtbench.*`:

- **separate**: the real `rt_light.c` and `rt_climate.c` programs, linked with the mock bus
- **combined**: `combined_sensors.c`, one process and one thread

Each run has a 5 s warm-up, then 120 s of baseline (CPU time from
`/proc/<pid>/schedstat` in ns, RSS from `/proc/<pid>/status`), then a 30 s
fault in the **light** read path, then 15 s after. Two faults:

- **crash**: `abort()` inside the light read, like a driver bug
- **hang**: the light read blocks for 30 s, like a stuck bus, then resumes

The script counts BME280 cycles during the fault (3 expected), finds the
longest BME280 gap, and records whether the hub logged `sensor_missing`. No
supervisor runs, so a failure is never repaired: the experiment measures how
far a failure spreads, not recovery. Recovery on the real system is already
shown in EVALUATION.md §5.1.

**Mock I2C, not the real bus.** This leaves the service's sensors alone and
makes both configurations do identical work. As a result, CPU does not
include real I2C transfer time, and RSS is for mock builds. The comparison is
between the configurations, not of absolute production numbers.

**Must run on Linux** (the Pi). The sensor loop uses `clock_nanosleep` and
the mock uses `EREMOTEIO`, both missing on macOS.

## Interference with the running service

- Neither script stops, signals or reconfigures `roomtrace.service`. Neither
  uses `/var/lib/roomtrace`, `/dev/i2c-1` or the service's hub socket.
  `run_d.sh` refuses a data directory under `/var/lib/roomtrace`.
- Shared resources are only CPU and the SD card. `run_e.sh` adds 3–4 small
  processes. The `max` workload with per-record fsync keeps the SD card busy
  with fsyncs for up to about a minute. That can delay the service's own
  once-a-second fsync, and so the readings behind it, but nothing should be
  lost: datagrams wait in the socket queue. Each results file records
  whether the service was active. Afterwards, check the service log for gaps.
