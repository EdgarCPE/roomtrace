# DESIGN: RoomTrace

This describes the system as it ended, not as first planned. The hub,
log and supervisor (Edgar) are tested on augusta (x86-64 and 32-bit
builds) with stand-in sensors (`tests/fake_sensor`). Leen reports that the
real sensors are integrated and working on the Pi, that fault recovery was
verified, and that both mechanism experiments are done; the measured
results are in EVALUATION.md, and none are repeated here.

## 1. Architecture

```
  BME280 (I2C)              VEML7700 (I2C)
      |                          |
  bme280 process            veml7700 process          (sensors/, Leen)
      |  reading x3 / 10 s       |  reading / 1 s
      |  heartbeat / 1 s         |  heartbeat / 1 s
      |  status on change        |  status on change
      +------------+-------------+
                   |  Unix domain socket, SOCK_DGRAM
                   |  /tmp/roomtrace/hub.sock, 1 JSON message per datagram
                   v
                  hub  ------------------------------->  roomtrace.log
                   |   validate, track seq and liveness    append-only, CRC32,
                   |                                       fsync <= 1/s, rotated
                   |  pipe on fd 3: "alive" / "missing X" / "back X"
                   v
              supervisor  ---------------------------->  supervisor.log
      starts hub + sensors, restarts with backoff,       same record format,
      kills a hung hub or a silent sensor,               hourly heartbeat
      hourly heartbeat (liveness, RSS, counts)
                   ^
                systemd (roomtrace.service, Restart=always)
```

Rates (from `include/roomtrace_msg.h`): light 1 reading/s; BME280 one
sample every 10 s sent as 3 readings (temperature, humidity, pressure);
each sensor 1 heartbeat/s; health records from the hub and supervisor
every hour. That is about 1.3 logged readings per second, roughly 20-25 MB
of log a day.

## 2. Components

**Sensors (Leen, `sensors/`).** One process per
sensor. Each reads its chip over I2C and sends JSON datagrams to the hub:
readings, a heartbeat every second (even while reads fail), and a status
message when its state changes. A sensor must send its first message
within 5 s of starting and exit 0 on SIGTERM. The hub and supervisor
tests use `tests/fake_sensor`, which speaks the same contract, so they run
without the hardware.

> **Based on Leen's report:** both sensor processes are integrated and
> work independently, with buffering and error handling. Leen's sensor
> code is not on this branch (`edgar-hub-storage`), so the details above
> describe what the hub and supervisor require of the sensors, not a
> review of that code. How the sensors buffer, handle I2C errors and time
> their samples is documented with Leen's code.

**IPC contract (`include/roomtrace_msg.h`, revision 2, still marked
PROPOSED until Leen confirms).** Every message has `type` (reading,
heartbeat or status), `seq`, `sensor` and an ISO 8601 UTC `timestamp` with
milliseconds. Readings add `measurement`, `value` and `unit`. Fields may
come in any order. At most 256 bytes per datagram. SOCK_DGRAM keeps
message boundaries, so the hub never has to reassemble a stream, and a
sensor that dies cannot leave a half-message behind.

**Hub (`src/hub.c`).** Parses each datagram with cJSON
(`third_party/cjson`, unmodified) and rejects anything malformed,
oversized, out of the datasheet range, or containing a NUL byte. It
tracks each sensor's `seq` (logging lost messages and sensor restarts) and
when it was last heard (logging `sensor_missing` after 5 s of silence,
including a sensor never heard 10 s after startup, and `sensor_back`).
Readings and status messages are logged; heartbeats and rejects are only
counted. It prints only events, not readings. On SIGTERM it syncs the log,
writes `hub_stop` and exits 0.

**Append-only log (`src/rtlog.c`), mechanism D.** Each record is one line:
`RT1 <crc32> <seq> <len> <payload>`, written with one `write()` on an
`O_APPEND` descriptor. The CRC (our own table-driven CRC-32) covers seq,
length and payload. The hub fsyncs at most once a second while there is
unsynced data, and on shutdown. The log rotates at 16 MiB and keeps 30
files; `seq` continues across files.

**Supervisor (`src/supervisor.c`), mechanism E.** Starts the hub and both
sensors, and restarts any child that exits, with backoff from 1 s doubling
to 60 s (reset after 60 s of stable uptime). The hub writes a line on a
pipe (fd 3) at least every second. If it goes quiet for 10 s (120 s
allowed for a new hub's first line) the supervisor kills it and restarts
it. When the hub reports a sensor missing, the supervisor kills that
sensor so it gets restarted, but only once it has been up 5 s. On SIGTERM
it sends SIGTERM to every child, waits 5 s, then SIGKILLs any left. It
writes its own log in the same record format, including an hourly
heartbeat with each child's PID, uptime, start count and RSS.

**Tools.** `build/rtlogcat` checks logs read-only with the same parser as
recovery. `tools/soak_report.py` summarizes the logs after the soak run
(health records, memory, restarts, missing readings).

**Deployment (`deploy/`).** A systemd unit runs the supervisor as user
`roomtrace` with `Restart=always`. `install.sh` installs it and does not
need the Pi's hardware.

## 3. Mechanism mapping

| Mechanism | Component | Why the user needs it |
|---|---|---|
| D: custom storage, append-only log with a crash-consistency story | `src/rtlog.c`, used by the hub and supervisor | The value of RoomTrace is the record of what happened in the room. A Pi can lose power at any moment, so the log must survive a cut mid-write without losing earlier readings or silently keeping a damaged one. |
| E: multi-process architecture with IPC and a supervisor | `src/supervisor.c`, `src/hub.c`, the sensor processes, the Unix socket | A monitor that stops silently is worse than none. One sensor's I2C fault must not stop the other sensor or the log, and any crashed or hung process must come back on its own and leave a trace in the log. |

## 4. Failure modes

| Component | Failure | How it is detected | What the system does | What the log shows |
|---|---|---|---|---|
| Sensor | Crashes or exits | Supervisor gets SIGCHLD | Restarts it with backoff | `child_exit`, `restart_scheduled`, `child_start` (supervisor); `sensor_restarted` (hub, seq reset) |
| Sensor | Hangs, or never sends after starting | Hub hears nothing for 5 s (10 s after hub start) | Hub reports it; supervisor kills it once it has been up 5 s, then restarts it | `sensor_missing`, `watchdog_kill`, `child_exit`, later `sensor_back` |
| Sensor | Sends bad data | Hub validation | Rejects and counts it; valid messages unaffected | Reject count in `hub_heartbeat` |
| IPC | Messages dropped | Gap in the sensor's `seq` | Counts the lost messages | `messages_lost` |
| Hub | Crashes | Supervisor gets SIGCHLD | Restarts it; log recovery runs on open | `child_exit`; `hub_start`, `log_recovered` |
| Hub | Hangs | No watchdog line for 10 s | Supervisor kills and restarts it | `watchdog_kill`, `child_exit` |
| Log | Write fails part-way | `write()` result | Cuts back to the last full record and counts it | `write_errors` in `hub_heartbeat` |
| Log | fsync fails | `fsync()` result | Hub exits 2 (unsynced data may be gone); restarted, recovery runs | `child_exit` with exit 2, then `log_recovered` |
| Log | Power cut mid-write | On next open, every record is checked (format, length, CRC, seq) | Keeps everything up to the last valid record; moves the rest to `<log>.tail` | `log_recovered{kept,cut_bytes}` |
| Supervisor | Crashes | systemd | `Restart=always` restarts the whole service | Journal; `supervisor_start` |
| Disk | Log grows without bound | Size check before each write | Rotates at 16 MiB, keeps 30 files | Rotation count in `hub_heartbeat` |

## 5. Storage and data

- **What:** every valid reading and status message, plus hub and
  supervisor events and hourly health records. Heartbeats are counted, not
  stored.
- **Rate:** about 1.3 readings/s, about 20-25 MB/day.
- **Format:** text lines `RT1 <crc32> <seq> <len> <json>`, readable with
  `cat` and checkable with `rtlogcat`.
- **Retention:** 16 MiB per file and 30 files, about 480 MiB, which is
  roughly three weeks at the expected rate.
- **Power cut mid-write:** on the next start the hub checks every record
  and keeps everything up to the last one that is complete, has the right
  CRC and continues the sequence. Anything after it is copied to
  `<log>.tail` (fsynced) and cut off before new data is accepted, so
  nothing damaged stays in the log and nothing cut is thrown away. Data
  written since the last fsync (at most about 1 s) can be lost. Rotation
  fsyncs the file before renaming it and fsyncs the directory after.
- **Tested so far:** recovery from a cut at every byte offset and a bit
  flip at every byte (`tests/test_log.c`), and real hub crashes during
  logging under the supervisor. A `kill -9` cannot tear a write on Linux,
  so the tests add the torn record themselves. Fault recovery on the Pi
  is reported in EVALUATION.md.

## 6. Constraints and substitutions

- **Sensors:** BME280 and VEML7700 over I2C. The hub and supervisor
  tests use `fake_sensor`, which sends the same messages at the same
  rates, so they run without the Pi. Testing with the real sensors was
  done by Leen on the Pi (EVALUATION.md).
- **Platform:** the hub, log and supervisor were developed and tested on
  augusta (x86-64), plus a 32-bit build (`gcc -m32`) because Pi OS may be
  32-bit.
- **Power cut:** the automated tests inject it by truncating and
  corrupting the log, since `kill -9` can't tear a write on Linux. Results
  from the hardware are in EVALUATION.md.
- **No specific user:** we designed for a general room rather than one
  named user, so targets are generic (see PROBLEM.md).
- **Narrowed claim:** RoomTrace records and protects the data but does
  not analyze it; the combined-sensor rule was not implemented (section 10).

## 7. Evaluation plan

The plan as set; the results are in EVALUATION.md.

| Measurement | Method | Target |
|---|---|---|
| Crash recovery (D) | Pull the Pi's power during logging, repeatedly; run `rtlogcat -a` before and after restart | No damaged record kept; nothing before the last fsync lost |
| fsync cost (D) | Time fsyncs on the Pi's SD card during a run | Fits within the 1 s sync interval |
| Kill any child (E) | `kill -9` each child, and `SIGSTOP` a sensor, during the soak | Restarted, the other sensor's readings continue, each fault in the log |
| 48-hour soak | `tools/soak_report.py` on the raw logs | Health records every hour; no steady RSS growth; every gap explained by an injected fault |
| Latency | Sensor timestamp vs. hub receive time | To measure; report the distribution |

## 8. Ownership

| Area | Owner |
|---|---|
| Hub, append-only log, supervisor, rtlogcat, soak report, deploy (`src/`, `tools/`, `deploy/`) | Edgar |
| BME280 and VEML7700 sensor processes (`sensors/`) | Leen |
| Combined analysis rule and CLI | Not implemented (future work) |
| Message contract, Makefile, README, CLAUDE.md | Shared |

## 9. Changelog: what changed since the first design

- Timestamps: proposed as Unix milliseconds; changed to ISO 8601 UTC with
  milliseconds, as agreed with Leen.
- Field order: proposed as fixed; now any order, parsed with cJSON instead
  of a hand-written parser.
- Heartbeats: proposed every 30 s; now every 1 s with a 5 s timeout,
  over the same socket as readings.
- Sanitizer tests could not fail on undefined behavior or a leak; fixed
  with `-fno-sanitize-recover` and dedicated exit codes.
- The hub only watched sensors it had already heard from; it now also
  reports a sensor that never sends after startup, and the supervisor acts
  on that report once the sensor is 5 s up.
- No log rotation at first; now 16 MiB files, 30 kept.
- The hub printed every reading to the journal; now it prints only events.
- The combined-sensor analysis and the CLI were planned but not built;
  they moved to future work.

## 10. Future work

- **Combined sensor analysis:** a rule using both sensors together. Not
  implemented.
- **CLI** for querying the log. Not implemented; `rtlogcat` and
  `tools/soak_report.py` cover checking and summarizing the logs.
- **A specific user** to set concrete thresholds and targets.
