# RoomTrace: Design Document

Authors: Leen (sensor processes, I2C drivers, testing on the Pi) and Edgar (hub, logging, supervisor and recovery)

Version: 2026-12-09. The changelog at the end lists how the design has changed since the first version (M2, 2026-10-28).

## 1. Architecture

Ghala's side of a shared room takes direct sun from about 10 a.m. to 4 p.m. while she is in class. RoomTrace sits in the room all day, unattended, and answers a past-tense question for her: when did her side get bright, did the air warm up afterward, by how much, and how long did it take. Two facts drive the design. First, nobody is in the room while it happens, so one crash at 11 a.m. must not cost the whole day. Second, Ghala will act on the history, so a history that silently loses data is worse than having none.

![Figure 1: RoomTrace processes, data flows and rates.](architecture.svg)

The system is four processes on one Raspberry Pi 4, with the VEML7700 and the BME280 on the I2C bus `/dev/i2c-1` (Figure 1). The **veml7700** process reads the light sensor once per second on an absolute `clock_nanosleep` schedule. A slow read therefore does not delay later samples, and a missed deadline is skipped instead of being caught up with a burst of readings. The **bme280** process takes a BME280 forced-mode measurement every 10 s and reads the 8 data bytes in one burst. Both send JSON datagrams to the **hub**, which validates them and saves them (Mechanism D). The **supervisor** starts and watches the other three (Mechanism E), and systemd starts the supervisor. Both sensor processes use `I2C_RDWR` combined transfers on their own descriptors, so each register read is one atomic kernel operation and no locking is needed in user space. The detector and a way to show its results are designed (Section 5) but not built.

**Message format.** Every message is one datagram of at most 256 bytes sent to `/tmp/roomtrace/hub.sock`, as defined in `include/roomtrace_msg.h`:

```
{"type":"reading","sensor":"veml7700","seq":42,"timestamp":"2026-12-07T18:00:00.123Z","measurement":"light","value":1250.4,"unit":"lux"}
{"type":"status","sensor":"bme280","seq":7,"timestamp":"2026-12-07T18:00:00.456Z","state":"read_error","detail":"errno=121"}
```

There are three types. A `reading` has a measurement, value and unit. The BME280 sends temperature, humidity (`%RH`) and pressure (`hPa`) as three readings. A `status` has a state, `read_error` or `recovered`, and a short detail. A `heartbeat` is sent every second and has only the common fields. The `seq` field counts every message a process sends, starting at 0, and the timestamp is in UTC with milliseconds. The hub rejects a message with missing or extra fields, a wrong unit or a value outside the datasheet range.

## 2. Mechanism mapping

**Mechanism E (supervisor, hub socket, sensor processes).** The device is alone from 10 a.m. to 4 p.m., which is exactly when the data matters. If both sensors lived in one process, an I2C read that hangs on a loose wire would also stop the temperature history, and nobody would know until evening. With separate processes, one sensor failing costs half the evidence for a few seconds, not the day. A datagram socket has no connection, so the hub learns that a sensor is gone from silence. Each sensor sends a heartbeat every second from the same loop that samples, so a stuck read stops the heartbeat too. After 5 s of silence the hub reports the sensor missing to the supervisor over a pipe, and the supervisor kills it with SIGKILL if it has been up at least 5 s. The hub writes to the same pipe while it is alive, and is killed after 10 s of silence. A crash is caught by SIGCHLD. Restarts back off 1, 2, 4 … 60 s and the delay resets after 60 s of uptime. Children get SIGTERM if the supervisor dies, and systemd restarts the supervisor.

On the sensor side, a failed read never ends the process. It sends `read_error`, retries after 1, 2, 4 … 30 s, writes `DEGRADED` to the journal after 30 s of errors, and sends `recovered` with the outage length once a read works. While the hub is down or restarting, a sensor keeps its readings and status messages in memory (300 for light, 200 for climate, about 5 and 11 minutes) and resends them in order when the hub is back. Heartbeats are not kept, and an unsent heartbeat does not use up a `seq` number. If a buffer fills, the oldest message is dropped and the hub sees a hole in `seq`. The `seq` counter starts again at 0 when a sensor process restarts, so the hub can tell a restart (`seq` goes backwards) from a lost message (`seq` jumps ahead).

**Mechanism D (the log writer inside the hub).** Ghala will close her blinds or run the AC based on what RoomTrace shows. If a power blip corrupts the log and the device then reports "no sun today", she gets confidently wrong advice. The log must therefore never accept a damaged record, and it must record what was lost. Each record is one line, `RT1 <crc32> <seq> <len> <payload>`, written with one `write()` on a file opened for appending, and the file is synced at most once a second. A write that fails part way is cut back, and a failed sync stops the hub so that recovery runs on restart. On startup every record is checked for format, length, CRC and sequence. Everything after the last good record is copied to `<log>.tail`, cut off and recorded as `log_recovered`.

## 3. Storage and data

Each sensor's readings are stored raw with their own timestamps, and the detector will line them up later. This way, an alignment bug can be fixed later and the history replayed. The payload is the JSON message as received plus the time the hub got it, about 200 B per record. Per day that is 86,400 light and 25,920 climate records, about 22 MB. Text takes about ten times the space of a binary record, but it is easy to check by hand. The log rotates at 16 MiB and 30 old files are kept, so it never takes more than about 500 MB, which is about three weeks. The supervisor keeps its own log in the same format, with every start, exit and kill, and an hourly record of each process's liveness and memory. If power dies mid-write, only the unsynced tail is at risk, about 1 s of readings.

## 4. Failure-mode table

| Failure | Detected by | System response | Log shows |
|---|---|---|---|
| Sensor process crashes (`kill -9`) | supervisor, SIGCHLD | restart with backoff; `seq` goes back to 0 | `child_exit`, `restart_scheduled`, `child_start`, `sensor_restarted` |
| Sensor process hangs in an I2C read | no message for 5 s | SIGKILL, then restart | `sensor_missing`, `watchdog_kill` |
| One sensor unplugged | read fails; the process stays up | retries at 1, 2, 4 … 30 s; re-initialized on recovery | status `read_error`, `recovered` |
| Sensor replugged and back at power-on defaults (VEML7700 shut down, BME280 settings lost) | config read-back differs, or the chip returns its "skipped" value | treated as a read error and re-initialized, so it never reports a silent 0 | status `read_error`, `recovered` |
| BME280 board is really a BMP280 (chip id 0x58, no humidity) | chip id check | refused; keeps retrying | status `read_error`; journal names chip id 0x58 |
| Hub down or restarting | `sendto()` fails in the sensors | sensors buffer and resend in order | journal `HUB_UNREACHABLE`, `HUB_REACHABLE` |
| Hub hangs | no watchdog line for 10 s | SIGKILL, then restart | `watchdog_kill` |
| Power cut mid-write | scan on startup | cut back to last good record; tail kept in `.tail` | `log_recovered` |
| Log fills the card | size limit | oldest file deleted | rotation count in `hub_heartbeat` |
| Supervisor crashes | systemd | whole process tree restarts | journal, new `supervisor_start` |

## 5. Constraints and substitutions

Ideally we would measure the bed surface with an IR thermometer and the solar radiation with a pyranometer. In practice we have a BME280 (air temperature) and a VEML7700 (visible light), so the claim narrows to "the air on your side warmed X °C, Y minutes after direct sun began". The VEML7700 runs at gain 1/8 and 25 ms integration, its least sensitive setting, so that direct sun does not saturate it: 1.8432 lux per count (0.0576 × 8 × 4), 65,535 counts at most, which is about 120,794 lux. The conversion is linear. The datasheet's correction for high light is not applied, because it grows too quickly at these counts and has not been checked against a light meter. The 1.8432 figure itself comes from the datasheet table and remains unverified until it is compared with a light meter. The message format has no field for the raw count, but the count can be recovered by dividing the logged lux by the scale factor. The BME280 must be shaded on her side, or it measures its own heating from the beam, while the VEML7700 must sit in the beam. The Adafruit BME280 board we bought answers at 0x77 unless its SDO pin is wired to GND, so `bme280` tries 0x76 first and then 0x77 and logs which one answered. The Pi 4 has no real-time clock of its own and the setup has no RTC module, so the time comes from the network. The AC confound will be handled by noting AC and fan times by hand and making the "solar" claim only for AC-off days.

The automated tests replace the I2C layer with a mock bus at build time, so the installed programs have no simulation mode. The 48-hour soak and the demo use live sensors.

The planned detector, which is not built yet, smooths the lux (5 s median, then a 30 s moving average) and runs a state machine with separate on and off levels and minimum durations, so that a passing cloud does not split an episode. The starting values (10,000 / 5,000 lux, 5 / 3 min) are our own guesses, to be calibrated from the first recorded days. When an episode ends, it will compare the temperature slope afterward with the drift before, and report the lag, the rise and a verdict: solar, drift, no rise, or inconclusive.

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

**Verified so far.** The code builds without warnings under `-Wall -Wextra -Werror`, and `make test`, `make asan` and `make memcheck` pass. The tests cover the log (10,492 checks), hub, supervisor, deployment, log tools and 65 sensor unit checks. An end-to-end test runs both sensor programs against the real hub on a mock I2C bus: rates, a hub restart with nothing counted lost, an unplugged sensor, and a clean stop. On Dec 7 both sensors ran on the Pi, and their readings reached the hub log: light between 1,360 and 3,915 lux every second, and 21.3 °C, 52 %RH and 845 hPa every 10 seconds, with no gaps. Not yet measured on the Pi: the VEML7700 scale factor, the BME280 humidity calculation, the real unplug behavior and the timing under load.

## 7. Ownership map

| Component | Source | Owner |
|---|---|---|
| Sensor processes, I2C drivers, sender, error handling, sensor tests | `src/rt_*.c`, `veml7700.c`, `bme280.c`, `i2c.c`, `sender.c`, `health.c`, `loop.c`, `util.c` | Leen |
| Testing on the Pi and the 48-hour soak | setup guide in `docs/` | Leen |
| Message contract | `include/roomtrace_msg.h` | Leen and Edgar |
| Hub and log (Mechanism D) | `src/hub.c`, `src/rtlog.c`, `src/rss.c`, `third_party/cjson/` | Edgar |
| Supervisor (Mechanism E) and deployment | `src/supervisor.c`, `deploy/` | Edgar |
| Log checker and soak report | `src/rtlogcat.c`, `tools/soak_report.py` | Edgar |
| Detector and interface | not built | none |

## 8. Development and AI use

Each partner worked in their own Claude Code sessions and kept their own transcripts. Claude Code was used to plan and discuss the design, explain kernel interfaces, draft C code that was then read, tested and rewritten, review changes, and write test scripts. Hardware problems were investigated with real evidence such as `i2cdetect` output and logs. The running product contains no model and makes no calls to one. The product uses only `AF_UNIX` sockets, which `grep -rn AF_INET src/` confirms. The development transcripts are kept in `transcripts/`.

## Changelog

**2026-12-06 and 2026-12-07.** The light sensor changed from a BH1750 to a VEML7700, and IPC changed from `SOCK_SEQPACKET` with binary messages to `SOCK_DGRAM` with JSON. Messages gained a `type` field, `seq` counts every message from 0, and sensor error reporting was added. The log became checked text lines synced once a second. The dashboard, tag command, RTC module and clock check from M2 were not built.
