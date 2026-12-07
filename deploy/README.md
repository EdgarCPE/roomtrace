# Running RoomTrace on the Raspberry Pi

The supervisor runs as a systemd service and starts three children: the hub
and the two sensor processes. It restarts any child that dies or hangs, and
systemd restarts the supervisor itself.

```
systemd ── supervisor ─┬─ hub        (/opt/roomtrace/bin/hub)
                       ├─ bme280     (/opt/roomtrace/bin/bme280)
                       └─ veml7700   (/opt/roomtrace/bin/veml7700)
```

## 1. One-time setup

1. Enable I2C: `sudo raspi-config`, Interface Options, I2C, then reboot.
2. Check that both sensors answer, and save the output (CLAUDE.md asks for
   real evidence with any hardware bug):
   ```
   sudo apt install -y i2c-tools build-essential
   i2cdetect -y 1        # BME280 at 0x76 or 0x77, VEML7700 at 0x10
   ```

## 2. Build, install, start

From the repository root:
```
make
make test               # optional, takes about 1.5 minutes
sudo deploy/install.sh
```
`install.sh` copies `build/supervisor`, `build/hub`, `build/bme280` and
`build/veml7700` to `/opt/roomtrace/bin`, installs the systemd unit, creates
the `roomtrace` system user (in the `i2c` group through the unit), enables
the service at boot, and starts it. If a sensor binary is not built yet,
it warns, and the supervisor keeps retrying that sensor (at most every 60 s)
while the hub and the other sensor run. Nothing in the install needs the
sensors connected or I2C enabled: if the `i2c` group is missing, it is
created with a warning, and only the sensor processes need the hardware.

After rebuilding, run `sudo deploy/install.sh` again: it reinstalls and
restarts.

## 3. Check it

```
systemctl status roomtrace            # running? children listed under it
journalctl -u roomtrace -f            # live events (not every reading)
sudo tail -f /var/lib/roomtrace/roomtrace.log     # hub log: readings, events
sudo tail -f /var/lib/roomtrace/supervisor.log    # starts, exits, restarts
```

The journal shows events only: starts, exits, restarts, status messages,
rejected messages, sensors missing or back, and hourly heartbeats. Every
reading is in the hub log. Both logs have one record per line:
`RT1 <crc32> <seq> <len> <json>`.
Useful searches:
```
sudo grep '"event":"heartbeat"' /var/lib/roomtrace/supervisor.log      # hourly: liveness, RSS
sudo grep '"event":"hub_heartbeat"' /var/lib/roomtrace/roomtrace.log   # hourly: counts
sudo grep -E 'sensor_missing|sensor_back|watchdog_kill|child_exit' /var/lib/roomtrace/*.log
```
To check the logs for damage without changing them (read-only; safe while
the service runs, since the hub only appends):
```
cd /var/lib/roomtrace
~/roomtrace/build/rtlogcat -a roomtrace.log          # every file, oldest first
~/roomtrace/build/rtlogcat -a supervisor.log
~/roomtrace/build/rtlogcat -p -a roomtrace.log > readings.jsonl  # valid payloads only
```
It uses the same rules as crash recovery and reports each damaged byte
range (`DAMAGED ... where=middle|end`), each gap in `seq` (`SEQ_BREAK`), and
a summary per file; it exits 0 if everything is valid, 1 if it found a
problem, 2 if it could not read a file. `-v` lists every valid record. A
`where=end` range in `roomtrace.log` while the hub runs can be a record
being written; check again. After a crash, `<log>.tail` holds what
recovery cut off.

To read the logs without sudo, add yourself to the group:
`sudo usermod -aG roomtrace $USER` (log out and in again).

## 4. Stop, restart, remove

```
sudo systemctl stop roomtrace       # clean stop of everything (about 1 s)
sudo systemctl restart roomtrace
sudo systemctl disable --now roomtrace
sudo rm /etc/systemd/system/roomtrace.service && sudo systemctl daemon-reload
sudo rm -r /opt/roomtrace           # logs in /var/lib/roomtrace are kept
```

## 5. Fault injection for the 48-hour soak

The soak needs at least one injected fault, with detection and recovery
visible in the logs. Either:
```
sudo pkill -9 -x bme280             # supervisor logs child_exit, restarts it;
                                    # hub logs sensor_restarted (seq back to 0)
```
or unplug a sensor for ten minutes: its process keeps sending heartbeats
and `read_error` status messages, so the hub logs those, and the readings
return when it is plugged back in.

### After the soak: the report

When the 48 hours are up, stop the service (so the logs stop changing),
copy the logs somewhere safe unedited, and run the report on the copy:
```
sudo systemctl stop roomtrace
sudo cp -a /var/lib/roomtrace ~/soak-logs && sudo chown -R $USER ~/soak-logs
cd ~/roomtrace
python3 tools/soak_report.py ~/soak-logs --csv ~/soak-csv > ~/soak-report.txt
```
It changes nothing in the logs. It checks them with `build/rtlogcat` first
and uses only valid records, then reports:
- **INTEGRITY**: damaged records, seq breaks, missing rotated files.
- **SPAN**: start, end and length of the run.
- **HEALTH RECORDS**: the hourly records from the supervisor and the hub,
  and any interval longer than an hour.
- **MEMORY**: RSS of each process (first, last, min, max, growth per day);
  a steady rise within one process is flagged as a possible leak.
- **RESTARTS AND FAULTS**: a timeline of exits, kills, failed starts, hub
  restarts and log recoveries, sensors missing and back, lost messages.
- **MISSING READINGS**: for each sensor and measurement, expected (from
  the cadence in `roomtrace_msg.h`) versus received, coverage, the largest
  gaps, lost messages and status messages.
- **FINDINGS**: everything above worth a look, in one list.

`--csv` also writes `supervisor_health.csv`, `hub_health.csv`,
`memory.csv`, `gaps.csv` and `events.csv` for the plots in EVALUATION.md.
Exit 0 means the report was written; 2 means the logs or `rtlogcat` could
not be read.

## 6. What the sensor programs must do (Leen)

The supervisor and hub expect these of `bme280` and `veml7700`:

- **Name and place**: built as `build/bme280` and `build/veml7700`.
  The names must match the hub's sensor names, because the watchdog
  restarts a sensor by the name the hub reports.
- **Arguments**: none needed. Send to `RT_SOCK_PATH` from
  `include/roomtrace_msg.h` (`/tmp/roomtrace/hub.sock`). Taking an optional
  socket path as the first argument (like `tests/fake_sensor`) makes testing
  easier.
- **Messages**: exactly as in `include/roomtrace_msg.h` (revision 2, still
  marked PROPOSED, so please confirm it): `seq` from 0, +1 per message;
  a heartbeat every second, even while reads fail; a status message when
  the state changes.
- **Liveness**: if the hub hears nothing from a sensor for 5 s, the
  supervisor kills and restarts it. So never block longer than that, even
  on a stuck I2C read. A sensor that never sends anything is reported
  missing 10 s after the hub starts and restarted the same way, even if it
  started late: so send the first heartbeat within 5 s of starting.
- **Signals and exit**: on SIGTERM, close the socket and exit 0 promptly
  (the supervisor sends SIGKILL after 5 s). Exit non-zero on a fatal error;
  the supervisor restarts it with backoff (1 s, 2 s, ... 60 s).
- **Output**: one line per event worth seeing, not one per reading: the
  journal keeps everything printed.

## Notes

- **Clock**: a Pi without network or a real-time clock may boot with the
  wrong time. Readings are still accepted and logged; log order (`seq`)
  stays correct even when timestamps are not.
- **Socket**: `/tmp` is private to the service, so a sensor started by hand
  outside the service cannot reach the service's hub (and vice versa). Stop
  the service before testing a sensor by hand against a hand-started hub.
- **Disk**: about 20-25 MB of hub log per day at the planned rates. The
  hub rotates its log: before `roomtrace.log` passes 16 MiB it becomes
  `roomtrace.log.1` (older files shift to `.2`, `.3`, ...), and only the 30
  newest old files are kept, so the hub log never takes more than about
  500 MB (about three weeks of readings). Records keep one unbroken `seq`
  across the files; read them oldest first:
  `cat $(ls -v roomtrace.log.* | tac) roomtrace.log`. Each rotation is
  printed to the journal and counted in `hub_heartbeat`. The supervisor log
  uses the same limits but grows far more slowly.
