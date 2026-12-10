# RoomTrace: Evaluation

Authors: Leen and Edgar. Version: 2026-12-10.

This report covers what we measured on the Raspberry Pi 4 during the soak, what the automated tests show, and what we did not measure. Every number in Sections 2–6 comes from the raw logs in `logs/` and was recomputed by `docs/evaluation-data/verify_eval.py`. That script reads the logs read-only and checks every record's CRC-32 itself, without using `rtlogcat` or `tools/soak_report.py`. Its output is `docs/evaluation-data/verified_metrics.json`, and it draws the figures in `docs/evaluation-data/figures/`. Statements that are design reasoning rather than measurement are labeled **theoretical**.

**Who did what.**

| Part | Contributor |
|---|---|
| Hub, log writer, supervisor, deployment, `rtlogcat`, `tools/soak_report.py` (the CSVs in `docs/evaluation-data/` and `docs/soak-summary.txt`) | Edgar |
| Sensor programs and drivers; setting up the Pi and running the soak; the idle and loaded monitoring sessions, including the window times and CPU observations in Sections 4.1 and 6 | Leen |
| `verify_eval.py`, the figures, and the first draft of this report. Written in Leen's Claude Code session (`transcripts/leen/25a24643-…jsonl`), at her direction and with her review | Claude Code |
| `bench/` experiment code (Section 7). Written in the same session | Claude Code |

## 1. What was run

| Run | Log | Span | Contents |
|---|---|---|---|
| Soak | `logs/roomtrace.log`, `logs/supervisor.log` | 2026-12-07 07:01:11 to 2026-12-09 23:44:01 UTC, **64.71 h** continuous | live BME280 and VEML7700 on the Pi, deployed with systemd; one injected fault at hour 64.65 |
| Performance window | `logs/performance-test.log` | 2026-12-10 00:31:00 to 00:33:59 UTC, **3 min** | 234 hub-log records, continuing the same hub log (record seq 306595–306828); contains the idle and loaded monitoring windows (Section 4) |

All times in this report are UTC. The team's notes give local times in MST (UTC−7), so 17:31 MST on Dec 9 is 00:31 UTC on Dec 10.

The soak ran for 64.7 h instead of 48 h. The first 48 hours contain no fault. The fault (Section 5) was injected later, during the extended run.

**Integrity of the evidence.** All 302,930 hub records, 71 supervisor records and 234 performance-window records pass the CRC-32, length and sequence checks: 0 damaged records and 0 sequence breaks in each file. This agrees with `rtlogcat` (`docs/soak-summary.txt`).

## 2. Data completeness and loss (domain metric)

The metric this product depends on is **sustained sample rate with drop accounting**: a history with silent holes gives Ghala wrong answers (DESIGN §1). Two independent checks were used.

**Sequence accounting.** Each sensor numbers every message it sends, including heartbeats that the hub counts but does not store. Across the soak, consecutive light readings always differ by exactly 2 in `seq` (one reading plus one heartbeat each second, 232,969 of 232,969 steps). BME280 readings follow the pattern +1, +1, +11 in every cycle (temperature, humidity, pressure, then ten heartbeats). The only exception is the planned restart, where `seq` returns to 0. The hub's own counter agrees: `lost=0`, `rejected=0` and `write_errors=0` in all 64 hub heartbeats.

**Counts against the timestamp span.**

| Stream | Period | Expected | Logged | Missing | Coverage |
|---|---|---|---|---|---|
| veml7700/light | 1 s | 232,970 | 232,970 | 0 | 100.00% |
| bme280/temperature | 10 s | 23,298 | 23,298 | 0 | 100.00% |
| bme280/humidity | 10 s | 23,298 | 23,298 | 0 | 100.00% |
| bme280/pressure | 10 s | 23,298 | 23,298 | 0 | 100.00% |

For the BME280, the timestamp span alone predicts 23,297.3 cycles, because the restart in Section 5.1 started a new 10 s schedule 6.6 s early. The count is therefore taken from the intervals instead. No interval between BME280 readings is longer than 10,003 ms, so no 10 s sample is missing. With sequence accounting, that gives 0 missing readings.

**Correction to the earlier summary.** `docs/soak-summary.txt` and `docs/evaluation-data/gaps.csv` report one missing light reading at 23:34:44–23:34:46. That reading was late, not missing. Light `seq` 464826, taken at 23:34:45.469, reached the hub at 23:34:46.077 (608 ms late), and its neighbours 464824 and 464828 are both present. The soak report looks for gaps in hub *receive* times, so one late arrival looks like a gap. The raw record is:

```
RT1 0b1e4f0c 302204 177 {"rx":"2026-12-09T23:34:46.077Z","msg":{"type":"reading","sensor":"veml7700","seq":464826,"timestamp":"2026-12-09T23:34:45.469Z","measurement":"light","value":0.0,"unit":"lux"}}
```

**Hub throughput.** At its last heartbeat (uptime 230,400 s), the hub had received 760,318 datagrams and rejected none. Of these, 460,799 were heartbeats (counted, not stored) and 299,519 were sensor readings (stored). Its log then held 299,583 records: those 299,519 readings plus 64 records the hub writes itself (`hub_start` and the 63 earlier `hub_heartbeat` records).

## 3. Latency: sensor timestamp to hub log

![Sample-to-log latency](evaluation-data/figures/latency_distribution.svg)

**Method.** Latency is the hub's receive time (`rx`) minus the sensor's `timestamp`, for every reading. Both come from `CLOCK_REALTIME` on the same Pi. The sensor reads the clock right after a successful I2C read (`src/rt_light.c`, `src/rt_climate.c`), and the hub reads it when it logs the datagram (`src/hub.c`). Both are formatted to whole milliseconds by truncation (`tv_nsec / 1000000`).

**Measurement limitation.** Because both ends are truncated to 1 ms, a logged latency of 0 means the true latency was **under 1 ms**, not zero. A logged value of *k* ms means the true value was between *k*−1 and *k*+1 ms. Most readings are logged as 0, so the figure shows a count per millisecond bucket on a log scale rather than a box plot, which would collapse to a line at 0. The design planned monotonic send and receive times with finer resolution (DESIGN §6). That instrumentation was not built, so sub-millisecond latency was not measured.

| Stream (soak, n) | 0 ms | p50 | p99 | p99.9 | max |
|---|---|---|---|---|---|
| veml7700/light (232,970) | 99.96% | 0 | 0 | 0 | 608 |
| bme280/temperature (23,298) | 99.98% | 0 | 0 | 0 | 1 |
| bme280/humidity (23,298) | 94.36% | 0 | 6 | 9 | 15 |
| bme280/pressure (23,298) | 94.32% | 0 | 6 | 9 | 15 |

All values in ms. Percentiles use linear interpolation.

**Observations.**
- The light stream had three readings at 100 ms or more: 398 ms (23:34:09), 608 ms (23:34:45) and 262 ms (23:43:52), all on Dec 9, in the last ten minutes of the soak. No other reading in 64.7 h took more than 5 ms. The logs do not show what caused the three delays.
- Humidity and pressure carry the timestamp of the BME280 measurement, which is shared with temperature, and are sent after temperature. Their 5–9 ms values therefore include the time spent sending the earlier messages, not only delivery. The hub also fsyncs its log up to once a second, which may delay the next datagram. This is a plausible explanation, but the logs do not show it.
- **Against the targets** (p99 < 5 ms idle, DESIGN §6): over the soak, light and temperature meet it at 1 ms resolution. Humidity and pressure (p99 6 ms) do not, for the reason above. The loaded results are in Section 4.

## 4. Sampling interval and jitter

![Sampling interval deviation](evaluation-data/figures/sampling_jitter.svg)

**Method.** Deviation is the interval between consecutive sensor timestamps minus the nominal period (1,000 ms light, 10,000 ms BME280), at 1 ms resolution. This is interval-to-interval jitter. It is not the planned "read time vs deadline" measurement, which needs monotonic deadline times the sensors do not log.

| Stream | Run | Intervals | Exactly nominal | p99 interval | Range |
|---|---|---|---|---|---|
| light | soak | 232,969 | 98.79% | 1,000 ms | 994–1,004 ms |
| BME280 | soak, restart excluded | 23,296 | 94.11% | 10,003 ms | 9,997–10,003 ms |

**One BME280 interval is excluded:** the 3,446 ms interval from 23:40:22.444 to 23:40:25.890 spans the `kill -9` restart (Section 5.1). It reflects the restart, not sampling jitter. With it excluded, every soak interval deviates from nominal by at most 6 ms: light −6 to +4 ms, BME280 −3 to +3 ms. The design target was p99 < 20 ms idle and < 50 ms loaded.

### 4.1 Idle versus loaded CPU

![Idle vs loaded readings](evaluation-data/figures/perf_idle_vs_loaded.svg)

**Method.** The team monitored the Pi twice during the performance run. CPU load came from four concurrent `timeout 60s yes > /dev/null` processes, one per core of the Pi 4. The monitoring windows were recorded in MST and converted to UTC here:

| Condition | MST (Dec 9) | UTC (Dec 10) |
|---|---|---|
| Idle | 17:31:18–17:31:28 | 00:31:18–00:31:28 |
| Loaded | 17:32:51–17:33:01 | 00:32:51–00:33:01 |

A reading belongs to a window when its sensor timestamp falls in one of the listed seconds, end second included. The terminal output from these sessions is not in the repository. The windows and load command come from the team's notes, and only the readings themselves come from `performance-test.log`.

| Measure | Idle | Loaded |
|---|---|---|
| Light readings (latency n) | 11, all 0 ms | 11, all 0 ms |
| Light intervals (jitter n) | 10, all exactly 1,000 ms | 10: nine at 1,000 ms, one at 998 ms (−2 ms) |
| BME280 cycles | 1 (00:31:25.890): temperature, humidity and pressure all 0 ms | 1 (00:32:55.887): temperature 0 ms, humidity and pressure 5 ms |
| BME280 intervals | 0 (only one cycle in the window) | 0 |
| Sequence gaps | none | none |

**Result.** At 1 ms resolution, the loaded window shows no latency increase for light readings. It has one −2 ms light interval, within the soak's idle range of −6 to +4 ms. The two 5 ms BME280 values under load match the soak pattern for humidity and pressure (Section 3), where 5–9 ms values occur in about 5.6% of cycles without any load. Both windows meet the design targets (jitter < 50 ms loaded, latency < 20 ms loaded).

**Limits of this test.** Each window is 11 s long: 11 light readings, 10 light intervals and a single BME280 cycle per condition. The plan called for 1 h of each. Percentiles cannot be estimated from samples this small, so the report gives every value instead. **This test shows that no gross degradation occurred during these 11 s under full CPU load. It does not establish a loaded p99.** The light interval deviation and BME280 latency under load fall inside the idle soak range, so this small sample cannot tell load effects from ordinary variation.

## 5. Fault injection

### 5.1 On the Pi: `kill -9 bme280` (DESIGN §4, row 1)

Injected at hour 64.65 of the soak, after the first 48 hours. Supervisor log:

```
RT1 40040df1 68 114 {"t":"2026-12-09T23:40:23.855Z","event":"child_exit","child":"bme280","pid":6376,"signal":9,"uptime_ms":232752440}
RT1 19c93d18 69 93 {"t":"2026-12-09T23:40:23.863Z","event":"restart_scheduled","child":"bme280","delay_ms":1000}
RT1 4043842c 70 93 {"t":"2026-12-09T23:40:24.855Z","event":"child_start","child":"bme280","pid":10975,"start":2}
```

Hub log (abridged to the relevant records):

```
RT1 304a54dd 302642 181 {"rx":"2026-12-09T23:40:22.444Z","msg":{"type":"reading","sensor":"bme280","seq":302577,...,"measurement":"pressure",...}}
RT1 815b162e 302644 177 {"rx":"2026-12-09T23:40:23.471Z","msg":{"type":"reading","sensor":"veml7700","seq":465502,...}}
RT1 ff12f0b8 302645 177 {"rx":"2026-12-09T23:40:24.471Z","msg":{"type":"reading","sensor":"veml7700","seq":465504,...}}
RT1 5c719d76 302646 177 {"rx":"2026-12-09T23:40:25.471Z","msg":{"type":"reading","sensor":"veml7700","seq":465506,...}}
RT1 7d2b38d5 302647 104 {"rx":"2026-12-09T23:40:25.890Z","event":"sensor_restarted","sensor":"bme280","seq":0,"expected":302580}
RT1 261e47c3 302648 176 {"rx":"2026-12-09T23:40:25.890Z","msg":{"type":"reading","sensor":"bme280","seq":0,...,"measurement":"temperature","value":18.86,"unit":"C"}}
```

| Step | Time (UTC) | Since exit |
|---|---|---|
| Last BME280 reading before the kill | 23:40:22.444 | — |
| Supervisor logs `child_exit` (signal 9) | 23:40:23.855 | 0 |
| Restart scheduled, 1,000 ms backoff | 23:40:23.863 | 8 ms |
| New bme280 process started (pid 10975) | 23:40:24.855 | 1.000 s |
| Hub logs `sensor_restarted` and the first new reading | 23:40:25.890 | 2.035 s |

**Result.** The crash was detected and logged, and the sensor recovered with no human action. The interval between BME280 readings across the fault was 3,446 ms, shorter than the 10 s period, so **no BME280 reading was missed**. The hub told a restart apart from a loss: `seq` went back to 0 where 302580 was expected, and no `messages_lost` was logged. **The light sensor was unaffected**: its readings at 23:40:23, :24 and :25 arrived on time while bme280 was down. That is the isolation Mechanism E is meant to provide. The performance window, 51 minutes later, shows the new bme280 process still running (`seq` 3952 at 00:31:05).

**Not measured:** the time from the `kill` to detection. The log has no timestamp for the kill command, so the DESIGN target "crash seen < 1 s" can be neither confirmed nor refuted.

### 5.2 Other rows of the failure-mode table

Only row 1 was injected on the Pi. The remaining rows have evidence only from automated tests, which run without hardware (mock I2C bus, real hub and supervisor processes). According to `DEVLOG.md`, the last full run passed: `test_log` 10,492 checks, `test_hub` 30/30, `test_supervisor` 22/22, `test_deploy` 6/6, `test_logcat` 15/15, `test_soak_report` 17/17, plus 65 sensor unit checks. These were not rerun for this report.

| Failure (DESIGN §4) | Evidence | On the Pi? |
|---|---|---|
| Sensor crash (`kill -9`) | Section 5.1; `test_supervisor.sh` | **Yes** |
| Sensor hangs in a read | `test_supervisor.sh` 13 and 17–19: a SIGSTOPped sensor is reported missing by the hub and killed by the supervisor; a late-starting silent sensor is killed after 5 s up | No |
| Sensor unplugged | Sensor end-to-end test on the mock bus (read errors, `recovered`) | No. README describes a manual one-minute unplug check, but no logged result exists |
| Replug at power-on defaults | `test_sensor_drivers.c`: VEML7700 found shut down after a replug is reported as an error and re-initialized | No |
| BMP280 board instead of BME280 | `test_sensor_drivers.c`: chip id 0x58 refused | No |
| Hub down or restarting | Sensor end-to-end test: hub restarted, nothing counted lost | No |
| Hub hangs | `test_supervisor.sh` 12: SIGSTOPped hub killed by the watchdog and restarted | No |
| Power cut mid-write | `test_log.c` cuts the log at every byte offset and flips every bit; `test_hub.sh` 17 and `test_supervisor.sh` 22 recover injected torn records (exactly the torn bytes cut, kept in `.tail`, `log_recovered` logged, `seq` unbroken) | **No real power pull** |
| Log fills the card | `test_log.c` rotation tests, including a crash at each of the 5 rotation steps; `test_hub.sh` 25–27 | **No.** The hub that ran the soak had no rotation code (Section 6), so the log grew to 58.6 MiB in one file |
| Supervisor crashes | systemd `Restart=always`; `test_deploy.sh` checks the unit file | No |

The soak contains no `log_recovered` record: the hub started on an empty log (`hub_start`, `records: 0`) and was never restarted.

## 6. Resource footprint

![Resident memory per process](evaluation-data/figures/memory_rss.svg)

**Memory.** The supervisor records each process's VmRSS in its hourly heartbeat, 64 samples per process:

| Process | RSS (kB), all 64 samples | Growth |
|---|---|---|
| hub | 1,468 | 0 |
| supervisor | 1,516 | 0 |
| bme280 | 1,540 | 0 |
| veml7700 | 1,568 | 0 |

The total is 6,092 kB, against a target of under 10 MB per process and under 5% growth. RSS did not change by even one kB in 64 hours, which is consistent with processes that allocate nothing after startup. There is no RSS sample for the restarted bme280 (pid 10975), because the soak log ends before the next hourly heartbeat. The hub's own heartbeat reports the same 1,468 kB.

**CPU (reported, not archived).** Neither heartbeat records CPU time, and no CPU sampling is in the repository. During the idle and loaded monitoring windows (Section 4.1), the team watched per-process CPU on the Pi and recorded the following. The terminal output itself was not saved, so these values cannot be rechecked here:

| | Idle (00:31:18–00:31:28 UTC) | Loaded (00:32:51–00:33:01 UTC) |
|---|---|---|
| System CPU idle | about 99.2–99.9% in most samples | 0% |
| hub, supervisor | 0.0% | 0.0% |
| bme280, veml7700 | brief 0.5%, otherwise 0.0% | 0.0% |
| RSS | unchanged | unchanged |

These observations are consistent with the design target (under 5% of one core in total), but they cover about 20 s with no saved output, and no CPU data exists for the 64.7 h soak. With one decimal place, 0.0% means less than 0.05% of a core over the refresh interval, not zero.

**Disk, and why the log was never rotated.** The hub log holds 302,930 records in 64.71 h, about 4,680 an hour. It is 61,399,248 bytes (58.6 MiB) in one file, about 22.8 MB a day. That matches the design estimate of about 22 MB a day (DESIGN §3).

The current hub (`src/hub.c`, `src/rtlog.h`) rotates the log before it would pass 16 MiB (16,777,216 bytes). The deployed unit (`deploy/roomtrace.service`) passes no size argument, so the default applies. That hub would have rotated three times during the soak, leaving `roomtrace.log.1` to `.3` and a smaller active file. It did not, and the logs show why: **the hub that ran the soak was built from code older than log rotation.**
- Since commit `3140dd9` ("Log rotation", 2026-12-05), every `hub_heartbeat` contains `"rotations"` and `"rotate_errors"` fields. None of the 64 soak heartbeats has them.
- The soak heartbeat format (`received` … `syncs`, `write_errors`, then `sensors`) matches `src/hub.c` as it was before `3140dd9`.
- `docs/soak-summary.txt` shows the same fact as `rotations=- rotate_errors=-`.

The log's own records cannot show exactly which older commit was built. They also cannot show which supervisor and sensor builds ran. Two consequences follow. First, the soak tested no rotation at all. Second, the hub features added in or after `3140dd9` were not running during the soak, among them the report of a sensor never heard from after startup (`e258c3a`). The log sync policy is the same before and after `3140dd9`: at most one fsync a second, `RT_LOG_SYNC_INTERVAL_MS 1000`. The fsync figures in Section 7 therefore describe the policy the current code uses.

## 7. Mechanism comparisons

The course asks for each menu mechanism to be compared experimentally with an alternative. Both experiments ran on the same Raspberry Pi 4 on 2026-12-10, with git `03fb1ec` checked out and `roomtrace.service` active. The headers of `bench/results/d_fsync_roomtrace_20261210T014634Z.csv` and `bench/results/e_isolation_roomtrace_20261210T015515Z.csv` record this. Method and code: `bench/README.md`. Every number below comes from those two CSVs, summarized by `bench/analyze.py` (output `docs/evaluation-data/bench_summary.json`). Statements labeled *theoretical* are reasoning, not measurement.

### 7.1 Mechanism D: periodic fsync versus fsync after every record

![Mechanism D comparison](evaluation-data/figures/d_fsync_comparison.svg)

**Method.** `bench/d_fsync.c` writes reading records with a 180-byte payload (soak records are mostly 177–181 bytes) through the unchanged production writer (`rt_log_append`, `rt_log_sync` in `src/rtlog.c`) to a new file on the Pi's SD card (ext4 on `/dev/mmcblk0p2`). Two policies:
- *periodic*: the hub's rule, fsync when dirty and at least 1,000 ms since the last fsync
- *per-record*: fsync after every append

Two workloads, each repeated 3 times per policy, alternating which policy ran first:
- *paced*: 10 records/s for 60 s, 600 records
- *max*: 2,000 records as fast as possible

Measures:
- **blocked**: the time the writer spent on each record (append plus any fsync it triggered)
- **durable**: the time from the start of the append until the fsync covering the record returned
- **throughput**
- **fsync count**
- **CPU time** from `getrusage`

| Workload | Policy | fsyncs per run | Blocked p50 / p99 / max (ms) | Durable p50 / p99 / max (ms) | Throughput (records/s) | CPU per record (µs) |
|---|---|---|---|---|---|---|
| paced | periodic | 60 | 0.034 / 0.094 / 8.7 | 506 / 1,003 / 1,009 | 10.0 | 92 (90–95) |
| paced | per-record | 600 | 5.26 / 8.80 / 16.0 | 5.26 / 8.80 / 16.0 | 10.0 | 190 (187–195) |
| max | periodic | 1 | 0.009 / 0.023 / 0.15 | 25.9 / 36.2 / 39.6 | 54,942 (50,532–60,039) | 11 (10–12) |
| max | per-record | 2,000 | 2.87 / 6.16 / 22.3 | 2.87 / 6.16 / 22.3 | 305 (302–310) | 104 (91–111) |

p50 and p99 are means over the 3 runs, max is the largest in any run, and ranges in parentheses are the min–max over runs. For *max periodic*, the whole run (about 0.04 s) finished before the 1 s timer, so its only fsync is the final one and its "durable" times measure the run's length. The p99 blocked times varied by less than 0.6 ms between runs for every policy.

**Trade-offs, as measured.**
- **Durability window.** This is what the hub gives up. Under the periodic policy a record waited up to 1,009 ms (p50 506 ms) before an fsync covered it. Per-record fsync shortened that to at most 22 ms. At RoomTrace's real rate of about 1.3 records/s, the periodic policy leaves about one second, one or two records, unsynced at any moment. "Durable" here means `fsync()` returned. Whether the SD card actually keeps the data through a power cut was not tested (Section 9).
- **Blocking.** Per-record fsync makes every record wait for the card: p99 8.8 ms paced, single records up to 22 ms. The periodic policy blocks a record for about 0.1 ms. In the hub, the once-a-second fsync still blocks the loop while it runs, between records, so a datagram arriving during it waits. The per-record runs show one fsync on this card takes about 3–16 ms. *Theoretical:* this matches the 5–9 ms delays seen on BME280 humidity and pressure in the soak (Section 3), but the soak cannot show that fsync caused them.
- **Throughput.** The writer reached 54,942 records/s with periodic fsync and 305 records/s with per-record fsync, a factor of about 180. Both are far above what RoomTrace needs (about 1.3 records/s). Per-record fsync would have about 230 times headroom, so throughput does not decide the choice for this product.
- **CPU.** Per-record fsync cost about twice the CPU per record in the paced runs (190 versus 92 µs). That is 0.19% versus 0.09% of one core at 10 records/s. Both are small.
- **fsync count.** At the same workload, per-record fsync issued 10 times as many fsyncs (600 versus 60 per minute). *Theoretical:* more fsyncs mean more small flash writes and more wear on the SD card. Wear was not measured.

**Conclusion.** For RoomTrace's rate, both policies are affordable. The once-a-second policy keeps the hub's per-record cost at about 0.1 ms and issues one fsync a second at most. The price is a durability window of about 1 s (measured up to 1,009 ms), which is close to the design target ("≤ 1 s lost per cut", DESIGN §6). The worst measured case, 1,009 ms, is slightly above it, and no power was actually cut. Per-record fsync would cut that window to about 20 ms for about 2× the CPU, 10× the fsyncs, and about 9 ms of blocking per record.

### 7.2 Mechanism E: two sensor processes versus one process

![Mechanism E comparison](evaluation-data/figures/e_isolation_comparison.svg)

**Method.** Both configurations ran against a private hub, built from the unchanged `src/hub.c` with its own socket and log under `/tmp`, on the test suite's mock I2C bus, with no supervisor:
- *separate*: the shipped `src/rt_light.c` and `src/rt_climate.c` as two processes
- *combined*: `bench/combined_sensors.c`, which reads both sensors in one process and one loop, built from the same driver, health, sender and ticker modules

Each run had four phases:
1. 5 s warm-up
2. 120 s baseline: CPU time from `/proc/<pid>/schedstat`, RSS from `/proc/<pid>/status`, summed over the sensor processes
3. 30 s fault in the **light** sensor's read path only (`bench/fault_i2c.c`): either `abort()` (crash) or a read that blocks for 30 s (hang)
4. 15 s after the fault

Readings were counted from the private hub's log. Each configuration and fault ran once.

| Configuration | Fault | Processes | RSS total (kB) | CPU in 120 s baseline (ms, % of one core) | Light / BME280 cycles, baseline | BME280 cycles during fault (3 expected) | Longest BME280 gap in fault | Hub flagged missing | Processes alive at end |
|---|---|---|---|---|---|---|---|---|---|
| separate | crash | 2 | 3,064 | 33.8 (0.028%) | 121 / 12 | **3** | 10.0 s | light only | 1 |
| combined | crash | 1 | 1,624 | 25.7 (0.021%) | 120 / 12 | **0** | 30.0 s (whole fault) | light and bme280 | 0 |
| separate | hang | 2 | 3,116 | 32.8 (0.027%) | 121 / 12 | **3** | 10.0 s | light only | 2 |
| combined | hang | 1 | 1,624 | 25.9 (0.022%) | 120 / 12 | **0** | 30.0 s (whole fault) | light and bme280 | 1 |

Both configurations produced the same baseline output: 120–121 light readings and 12 BME280 cycles in 120 s. Their memory and CPU are therefore measured under equal work.

**Trade-offs, as measured.**
- **Fault isolation.** This is what separation buys. With separate processes, a crash or a hang in the light sensor's read path cost the climate sensor nothing: 3 of 3 cycles, no gap longer than its 10 s period, and the hub flagged only the light sensor. With one process, the same light fault stopped the climate sensor for the whole 30 s (0 of 3 cycles), and the hub flagged both sensors missing. After the crash, the combined process was gone, so neither sensor produced anything in the 15 s after the fault (no supervisor ran). After the hang ended, both configurations resumed: each logged 17 light readings in the 15 s window after the fault.
- **Memory.** This is what separation costs. Two processes used 3,064–3,116 kB of RSS against 1,624 kB for one process, about 1.4–1.5 MB more (about 90%). The cost is a second copy of the C runtime and program image, not data.
- **CPU.** Two processes used 32.8–33.8 ms of CPU in 120 s against 25.7–25.9 ms for one process. That is about 7 ms more per 120 s, or 0.006% of one core.

*Theoretical, not measured:* with the real supervisor running, the separate configuration restarts only the failed sensor, as the soak showed (Section 5.1: restart in 1 s, the other sensor unaffected). In the combined configuration, a crash in either driver would restart both sensors. Killing a hung sensor, which the supervisor does when the hub reports it missing, would also kill the healthy one.

**Conclusion.** Isolation costs about 1.5 MB of RAM and a negligible amount of CPU. In exchange, a crash or hang in one sensor's driver does not stop the other sensor's history. For a device that is alone in the room when the data matters (DESIGN §1), this is the trade the design makes.

## 8. Requirements check

| Course requirement | Status |
|---|---|
| ≥ 48 h unattended run, timestamped startup | **Met:** 64.71 h; `supervisor_start` and `hub_start` at 07:01:11 |
| Heartbeat at least hourly with liveness, RSS and counts | **Met:** 64 supervisor and 64 hub heartbeats, every 3,600 s, no gaps |
| At least one injected fault, with detection, degradation and recovery in the log | **Met:** Section 5.1 (after hour 48, during the extended run) |
| Orderly state at the end | **Partly met:** all processes are up and logging, but the logs were copied while the system was running, so there is no `hub_stop`/`supervisor_stop` |
| Latency and timing distributions, idle and loaded | **Idle met** (soak, 64.7 h). **Loaded: partly.** One 11 s window, n = 11 light readings and 1 BME280 cycle, too few for a distribution (Section 4.1) |
| CPU and RSS per process, steady state and over the soak | **RSS met.** CPU: only reported spot observations, about 20 s, output not archived; none over the soak (Section 6) |
| One domain metric | **Met:** 100% coverage, 0 lost by sequence accounting |
| Fault-injection result for each failure mode | **1 of 10 on the Pi**; the rest from automated tests (Section 5.2) |
| Mechanism comparisons as experiments | **Met:** D (3 runs per policy and workload) and E (1 run per configuration and fault) on the Pi, with method, data and conclusion (Section 7) |
| Limitations stated plainly | Section 9 |

## 9. Limitations

- **Timing resolution.** All timestamps are truncated to 1 ms, so sub-millisecond latency and jitter are invisible. A latency of "0 ms" means less than 1 ms.
- **The soak ran an older hub build.** The hub that ran the soak predates log rotation (commit `3140dd9`; Section 6). The soak therefore validates that build, not the current `src/hub.c`. It never tested rotation, and the log grew to 58.6 MiB in one file. Which supervisor and sensor builds ran cannot be determined from the logs.
- **Very short loaded test.** One 11 s window per condition (11 light readings, 1 BME280 cycle) instead of the planned hour, so there are no loaded percentiles. The window times and the load command come from the team's notes, not from a saved terminal output.
- **CPU utilization not logged.** The only CPU figures are reported `top`-style spot readings from the same two windows. Their output was not saved, and there are none for the soak.
- **No real power-cut test.** Recovery from torn writes is shown only by tests that inject the tear. Whether fsync actually protects data across a power loss on the Pi's SD card is unproven.
- **Only one fault type injected on the hardware,** and only once. Detection time after the kill could not be measured.
- **Soak report false positive.** `tools/soak_report.py` flags a late reading as missing (Section 2). The CSVs it produced in `docs/evaluation-data/` are kept unchanged as generated, and Section 2 gives the corrected figure.
- **Light measurement is coarse.** At gain 1/8 and 25 ms, one count is 1.8432 lux, and the scale factor has not been checked against a light meter (DESIGN §5). 51.4% of light readings in the soak are exactly 0.0 lux; the maximum is 3,915 lux. Low indoor light is below what the sensor resolves.
- **No detection accuracy result.** The sun-episode detector and the interface were never built, so the detection-accuracy targets (DESIGN §6) cannot be evaluated.
- **Mechanism experiments are small and synthetic.**
  - D ran 3 repetitions per policy and workload, each 60 s or shorter, on one SD card. "Durable" means `fsync()` returned, not that the data survived a power cut.
  - E ran once per configuration and fault, on the mock I2C bus rather than the real sensors, with no supervisor. It shows what a fault does to the other sensor, not how the real I2C bus fails.
  - Both ran while `roomtrace.service` was active on the same Pi, so the service's own I/O and CPU use may have added small noise.
  - E's RSS and CPU are single samples over one 120 s baseline, not soak-length measurements.
- **Clock.** The Pi has no RTC and takes its time from the network. A clock step during the soak would show up as a latency or interval outlier. None larger than 608 ms was seen, but realtime-clock timestamps cannot rule out small slews.

## 10. Reproducing these numbers

```bash
python3 docs/evaluation-data/verify_eval.py
```

This prints the integrity and RSS summary, rewrites `docs/evaluation-data/verified_metrics.json` and the four soak figures, and never writes to `logs/`. The idle and loaded windows are set at the top of the script, in `WINDOWS`.

```bash
python3 bench/analyze.py
```

This reads the result CSVs in `bench/results/` (read-only), prints the Section 7 summary, and rewrites `docs/evaluation-data/bench_summary.json` and the two mechanism figures. To rerun the experiments themselves on a Pi, follow `bench/README.md`.
