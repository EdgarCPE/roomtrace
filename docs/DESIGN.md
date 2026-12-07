# RoomTrace: Design Document

Authors: Leen (sensor processes, I2C drivers, testing on the Pi) and Edgar (hub, logging, supervisor and recovery)
Version: updated 2026-12-07. The first version (M2, 2026-10-28) was written for a solo project; the Changelog at the end lists what changed and what it got wrong.

## 1. Architecture

Ghala's side of our room takes direct sun from about 10 a.m. to 4 p.m. while she is in class. RoomTrace sits in the room all day, unattended, and answers a past-tense question for her: when did her side get bright, did the air warm up afterward, by how much, and how long did it take. Two facts drive the design. Nobody is there while it happens, so one crash at 11 a.m. must not cost the whole day. And Ghala will act on the history, so a history that silently loses data is worse than none.

![Figure 1: RoomTrace processes, data flows and rates.](architecture.svg)

The system is four processes on one Raspberry Pi 4, with the VEML7700 and the BME280 on the I2C bus `/dev/i2c-1` (Figure 1). **veml7700** reads the light sensor once per second on an absolute `clock_nanosleep` schedule, so one slow read doesn't delay every later sample, and a missed deadline is skipped, not caught up with a burst of readings. **bme280** takes a BME280 forced-mode measurement every 10 s (at most about 9.3 ms with x1 oversampling) and reads the 8 data bytes in one burst. Both send JSON datagrams to the **hub**, which validates them and saves them (Mechanism D). The **supervisor** starts and watches the other three (Mechanism E), and systemd starts the supervisor. Both sensor processes use `I2C_RDWR` combined transfers on their own descriptors, so each register read is one atomic kernel operation and no locking is needed in user space. The detector and a way to show its results are designed (Section 5) but not built yet.

**Message format.** Every message is one datagram of at most 256 bytes sent to `/tmp/roomtrace/hub.sock`, as defined in `include/roomtrace_msg.h`:

```
{"type":"reading","sensor":"veml7700","seq":42,"timestamp":"2026-12-07T18:00:00.123Z","measurement":"light","value":1250.4,"unit":"lux"}
{"type":"status","sensor":"bme280","seq":7,"timestamp":"2026-12-07T18:00:00.456Z","state":"read_error","detail":"errno=121"}
```

There are three types. A `reading` has a measurement, value and unit. The BME280 sends temperature, humidity (`%RH`) and pressure (`hPa`) as three readings. A `status` has a state, `read_error` or `recovered`, and a short detail. A `heartbeat` is sent every second and has only the common fields. `seq` counts every message a process sends, starting at 0, and the timestamp is UTC with milliseconds. The hub rejects a message with missing or extra fields, a wrong unit or a value outside the datasheet range.

## 2. Mechanism mapping

**Mechanism E (supervisor, hub socket, sensor processes).** The device is alone from 10 to 4, exactly when the data matters. If both sensors lived in one process, an I2C read that hangs on a loose wire would also stop the temperature history, and nobody would know until evening. With separate processes, one sensor failing costs half the evidence for a few seconds, not the day. A datagram socket has no connection, so the hub learns that a sensor is gone from silence. Each sensor sends a heartbeat every second from the same loop that samples, so a stuck read stops the heartbeat too. After 5 s of silence the hub reports the sensor missing to the supervisor over a pipe, and the supervisor kills it with SIGKILL if it has been up at least 5 s. The hub writes to the same pipe while it is alive, and is killed after 10 s of silence (120 s is allowed at start, for log recovery). A crash is caught by SIGCHLD. Restarts back off 1, 2, 4 … 60 s and the delay resets after 60 s of uptime. Children get SIGTERM if the supervisor dies, and systemd restarts the supervisor.

On the sensor side, a failed read never ends the process. It sends `read_error`, retries after 1, 2, 4 … 30 s, writes `DEGRADED` to the journal after 30 s of errors, and sends `recovered` with the outage length once a read works. While the hub is down or restarting, a sensor keeps its readings and status messages in memory (300 for light, 200 for climate, about 5 and 11 minutes) and resends them in order when the hub is back. Heartbeats are not kept, and an unsent heartbeat does not use up a `seq` number. If a buffer fills, the oldest message is dropped and the hub sees a hole in `seq`. `seq` starts again at 0 when a sensor process restarts, so the hub can tell a restart (`seq` goes backwards) from a lost message (`seq` jumps ahead).

**Mechanism D (the log writer inside the hub).** Ghala will close her blinds or run the AC based on what RoomTrace shows. If a power blip corrupts the log and the device then reports "no sun today", she gets confidently wrong advice. So the log must never accept a damaged record, and it must say what was lost. Each record is one line, `RT1 <crc32> <seq> <len> <payload>`, written with one `write()` on a file opened for appending, and the file is synced at most once a second. A write that fails part way is cut back, and a failed sync stops the hub so that recovery runs on restart. On startup every record is checked for format, length, CRC and sequence. Everything after the last good record is copied to `<log>.tail`, cut off and recorded as `log_recovered`.

## 3. Storage and data

Each sensor's readings are stored raw with their own timestamps, and the detector will line them up later. This changes the memo's "aligned readings", but it means an alignment bug can be fixed and the history replayed. The payload is the JSON message as received plus the time the hub got it, about 200 B per record. Per day that is 86,400 light and 25,920 climate records, about 22 MB. The first design used a binary record of about 2 MB a day. Text costs about ten times the space and is much easier to check by hand. The log rotates at 16 MiB and 30 old files are kept, so it never takes more than about 500 MB, which is about three weeks. The supervisor keeps its own log in the same format, with every start, exit and kill, and an hourly record of each process's liveness and memory. If power dies mid-write, only the unsynced tail is at risk, about 1 s of readings.

## 4. Failure-mode table

| Failure | Detected by | System response | Log shows |
|---|---|---|---|
| Sensor process crashes (`kill -9`) | supervisor, SIGCHLD | restart with backoff; `seq` goes back to 0 | `child_exit`, `restart_scheduled`, `child_start`, `sensor_restarted` |
| Sensor process hangs in an I2C read | no message for 5 s | SIGKILL, then restart | `sensor_missing`, `watchdog_kill` |
| One sensor unplugged | read fails; the process stays up | retries at 1, 2, 4 … 30 s; re-initialised on recovery | status `read_error`, `recovered` |
| Sensor replugged and back at power-on defaults (VEML7700 shut down, BME280 settings lost) | config read-back differs, or the chip returns its "skipped" value | treated as a read error and re-initialised, so it never reports a silent 0 | status `read_error`, `recovered` |
| BME280 board is really a BMP280 (chip id 0x58, no humidity) | chip id check | refused; keeps retrying | status `read_error`; journal names chip id 0x58 |
| Value outside the sensor's range | hub validation | message rejected | printed to the journal and counted |
| Hub down or restarting | `sendto()` fails in the sensors | sensors buffer and resend in order | journal `HUB_UNREACHABLE`, `HUB_REACHABLE` |
| Hub hangs | no watchdog line for 10 s | SIGKILL, then restart | `watchdog_kill` |
| Power cut mid-write | scan on startup | cut back to last good record; tail kept in `.tail` | `log_recovered` |
| Log fills the card | size limit | oldest file deleted | rotation count in `hub_heartbeat` |
| Supervisor crashes | systemd | whole process tree restarts | journal, new `supervisor_start` |
| Slow memory leak | hourly memory records | found after the run by `tools/soak_report.py` | `heartbeat` |
| Wrong clock after a reboot with no network | not detected | readings are still logged in the right order | timestamps wrong |

## 5. Constraints and substitutions

Ideally I would measure the bed surface with an IR thermometer and solar radiation with a pyranometer. We actually have a BME280 (air temperature) and a VEML7700 (visible light), so the claim narrows to "the air on your side warmed X °C, Y minutes after direct sun began". The VEML7700 runs at gain 1/8 and 25 ms integration, its least sensitive setting, so direct sun doesn't saturate it: 1.8432 lux per count (0.0576 × 8 × 4), 65,535 counts at most, which is about 120,794 lux. The conversion is linear. The datasheet's correction for high light is not applied, because it grows too fast at these counts and hasn't been checked against a light meter. The message format has no place for the raw count, but it can be recovered by dividing the logged lux by the scale factor. The 1.8432 figure itself comes from the datasheet table and is unverified until it is compared with a light meter on the real sensor. The BME280 must be shaded on her side, or it measures its own heating from the beam, while the VEML7700 must sit in the beam [TBD: mounting photo]. The Adafruit BME280 board we bought answers at 0x77 unless its SDO pin is wired to GND, so `bme280` tries 0x76 first and then 0x77 and logs which one answered. The BME280's ±1 °C absolute accuracy matters less than its 0.01 °C resolution, because the detector works on changes. The Pi 4 has no real-time clock of its own and we have no RTC module, so the time comes from the network. The Pi stays on the network while it records. SD cards can claim a flush is done before it is, so power-cut tests prove our recovery logic, not the card. The AC confound will be handled by noting AC and fan times by hand and making the "solar" claim only for AC-off days. Ground truth comes from the blinds: clear days with blinds closed are controls, blinds open are positives, each with a short paper log.

The automated tests replace the I2C layer with a mock bus at build time, so the installed programs have no simulation mode. The 48-hour soak and the demo use live sensors.

The planned detector, which is not built yet, is more than a threshold. Smoothed lux (5 s median, then a 30 s moving average) drives a state machine with separate on and off levels and minimum durations, so a passing cloud doesn't split an episode (initial values 10,000 / 5,000 lux and 5 / 3 min, which are our own starting guesses, to be calibrated from the first recorded days). When an episode ends, it will compare the temperature slope afterward with the drift rate in the 15 minutes before, and report the lag, the rise and a verdict: solar, drift, no rise, or inconclusive.

## 6. Evaluation plan

| Measurement | Method | Target |
|---|---|---|
| Light sampling jitter | read time vs 1 s deadline, 1 h idle and 1 h under `stress-ng` | p99 < 20 ms idle, < 50 ms loaded |
| Sample-to-hub latency | monotonic send vs receive time, idle and loaded | p99 < 5 ms idle, < 20 ms loaded |
| CPU and memory | `/proc` per process, steady state and hourly over the 48 h soak | under 5% of one core total; under 10 MB each; under 5% memory growth |
| Detection accuracy | at least 10 labeled days (blinds open, blinds closed, overcast) | ≥ 90% of sun episodes found; ≤ 1 false "solar"; onset within ±5 min |
| E: crash recovery | `kill -9` each child; `kill -STOP` for hangs | crash seen < 1 s, hang ≤ 7 s; no reading lost when the hub is killed |
| D: power-cut recovery | at least 10 real power pulls plus the cut-at-every-byte test | 100% recover; no damaged record accepted; ≤ 1 s lost per cut |
| Fault injection | the rows of Section 4 triggered on purpose | each log line appears; system recovers on its own |

**Verified so far, with no hardware.** The code builds with no warnings under `-std=c17 -Wall -Wextra -Werror`, and `make test`, `make asan` and `make memcheck` pass. The tests cover the log (10,492 checks, including a cut at every byte), the hub (30), the supervisor (22), deployment (6), the log checker (15), the soak report (17) and the sensor code (65 unit checks). An end-to-end test runs both sensor programs against the real hub on a mock I2C bus (13 checks): readings arrive at the right rate, nothing is counted as lost across a hub restart, an unplugged sensor reports `read_error` and then `recovered`, both stop cleanly and the hub rejects nothing. None of this tests a real sensor: the VEML7700 scale factor, the BME280 humidity maths, the real unplug behaviour of the I2C bus and timing under load on the Pi are still to be measured.

## 7. Ownership map

| Subsystem | Owner |
|---|---|
| Sensor processes, I2C drivers, JSON sender, sensor-side error handling and buffering, sensor tests | Leen |
| Testing on the Pi, and the 48 h soak (the Pi is Leen's) | Leen |
| Hub, log format and recovery (Mechanism D) | Edgar |
| Supervisor, systemd unit, restart and recovery (Mechanism E), log tools | Edgar |
| Detector and interface | [TBD: agree owners] |

## 8. AI-use plan

Each partner works in their own clone and their own Claude Code sessions, and keeps their own transcripts. We use Claude Code to plan and argue about the design, explain kernel interfaces new to us, draft C code that we then read, test and rewrite, review changes in fresh sessions, and write test and fault-injection scripts. For hardware problems we paste real evidence (`i2cdetect`, `dmesg`, timings, logs) rather than describe it. Nothing on the Pi calls or contains any model: all detection logic is our own C code. The C product is in `src/`, tests are in `tests/` and offline report scripts are in `tools/`. The product uses only `AF_UNIX` sockets, which `grep -rn AF_INET src/` confirms in one step. Transcripts are copied out at every milestone.

## Status (2026-12-07)

Built and tested without hardware: both sensor processes, the hub, the log, the supervisor and the install scripts, merged into one repository. Not yet done: running on the real Pi and sensors, comparing them with a light meter and thermometer, the power-cut test, the 48 h soak, the detector and an interface.

## Changelog

**2026-12-07, after merging the sensor and hub code.** Messages gained a `type` field and lowercase sensor names, `seq` now counts every message from 0, and the `raw`, `flag` and `pid` fields were dropped. The `DEGRADED` state stays in the journal only. The record format became a checked text line synced once a second, not a binary batch every 10 s. The dashboard, the tag command, the RTC module, the shared bus fault report, the disk-full cleanup and the clock check were designed and are not built.

**2026-12-06, update for the two-person team.** The M2 version assumed a solo project. The light sensor changed from a BH1750 at 0x23 to a VEML7700 at 0x10. IPC changed from a `SOCK_SEQPACKET` connection with binary messages to a `SOCK_DGRAM` socket with JSON, so the hub learns about a dead sensor from silence alone. Sensor error reporting, which M2 had not designed, was added. M2 also missed that `seq` restarts when a process restarts.

**2026-10-28, M2.** First version. Readings are stored raw for each sensor instead of pre-aligned, and AC/fan tagging is part of the design.
