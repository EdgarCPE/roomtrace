# RoomTrace

RoomTrace is a CS 370 term project at Colorado State University. It is a Raspberry Pi 4 that stays in a room and records light and temperature all day. Its purpose is to answer one question for its user, Ghala: did the afternoon sun heat up her side of the room, and how long after the sun came in did it happen?

Authors: Leen and Edgar. Leen wrote the two sensor programs, and Edgar wrote the hub, the log and the supervisor.

## How it works

Four programs run on the Pi:

- `veml7700` reads the light sensor once a second.
- `bme280` reads temperature, humidity and pressure every 10 seconds.
- `hub` receives their messages on a Unix socket, checks them and writes them to a log.
- `supervisor` starts the other three and restarts any that crash or hang. The supervisor itself is started by systemd.

The design is described in `docs/DESIGN.md`, the problem in `docs/PROBLEM.md`, the measured results in `docs/EVALUATION.md`, and the message format in `include/roomtrace_msg.h`.

## What you need

- Raspberry Pi 4 with a power supply and a microSD card (16 GB or more)
- SparkFun VEML7700 light sensor (Qwiic), I2C address 0x10
- Adafruit BME280 (product 2652), I2C address 0x77, or 0x76 on some boards
- Two cables with a small plug on one end and four female sockets on the other
- A laptop on the same network

No soldering is needed. The BME280 comes with loose header pins, which are pressed into its holes. This works for testing, but the contact can be poor. If the BME280 keeps dropping out, a BME280 board with a Qwiic port is a more reliable choice.

## Set up from scratch

A detailed step-by-step version is in `docs/RoomTrace-Hardware-Setup-Guide.pdf`. This section is the short version.

**1. Put the system on the card.** Use Raspberry Pi Imager. Choose Raspberry Pi OS Lite (64-bit). In the settings, set a hostname, a user and password, Wi-Fi, your time zone, and turn on SSH.

**2. Wire the sensors with the power off.** Both sensors share the same four wires. The Pi connects to the light sensor, and the light sensor connects on to the BME280.

| Wire | Signal | Pi pin | BME280 pin |
|---|---|---|---|
| Red | 3.3 V | 1 | VIN |
| Blue | SDA | 3 | SDI |
| Yellow | SCL | 5 | SCK |
| Black | GND | 6 | GND |

Use 3.3 V only and never connect to a 5 V pin. Check the pin numbers against pinout.xyz before connecting anything.

**3. Log in and turn on I2C.**

```
ssh YOURUSER@YOURHOSTNAME.local
sudo raspi-config nonint do_i2c 0
sudo apt update
sudo apt install -y build-essential i2c-tools python3
sudo usermod -aG i2c $USER
sudo reboot
```

**4. Check that both sensors answer.**

```
i2cdetect -y 1
```

You should see `10` and `77` (or `76`). `i2cget -y 1 0x77 0xD0` should print `0x60`. If it prints `0x58`, the board is a BMP280 and has no humidity sensor.

**5. Check the clock.** `timedatectl` must report that the system clock is synchronized. Every reading carries a timestamp, and since the Pi has no clock module, it needs the network to keep the correct time.

**6. Copy the code, build, test and install.** On the laptop:

```
scp -r roomtrace YOURUSER@YOURHOSTNAME.local:~/
```

On the Pi:

```
cd ~/roomtrace
make
make test
sudo deploy/install.sh
```

The build treats warnings as errors, so it must finish without any. `make test` takes a few minutes and does not need the sensors. The install script copies the programs to `/opt/roomtrace/bin`, creates a `roomtrace` user, and installs and starts the service, which also starts automatically after a reboot.

## Check that it runs

```
systemctl status roomtrace
sudo tail -f /var/lib/roomtrace/roomtrace.log
journalctl -u roomtrace -f
```

The first command should report `active (running)`. The log shows every reading: one light line each second and three climate lines every 10 seconds. The journal shows only events, such as errors, restarts and rejected messages.

Each log line looks like `RT1 <crc32> <seq> <length> <json>`. The log rotates at 16 MiB and keeps 30 old files.

## Try a failure

Unplug the cable between the light sensor and the BME280 for one minute. The journal shows `SENSOR_ERR`, followed by `DEGRADED` after about 30 seconds. When the cable is plugged back in, `RECOVERED` appears. To stop a program on purpose:

```
sudo pkill -9 -x bme280
```

The supervisor restarts it, and both logs record the restart.

## The 48-hour run

Restart the service, note the time, and leave the Pi running for 48 hours. Afterwards, copy the logs and run the report as described in `deploy/README.md`.

```
python3 tools/soak_report.py ~/soak-logs --csv ~/soak-csv > ~/soak-report.txt
```

## Results

The full results, figures and limits are in `docs/EVALUATION.md`. In short:

- **Soak.** The system ran on the Pi for 64.7 hours (Dec 7 to Dec 9). The hub logged 302,930 records with no damaged record and no lost reading. Light readings arrived every second, and climate readings every 10 seconds.
- **Fault.** After hour 48, `bme280` was killed with `kill -9`. The supervisor restarted it after 1 s, and light readings continued without a gap.
- **Mechanism D.** Syncing the log once a second costs about 0.1 ms per record, against about 9 ms when syncing every record. The price is that a record can wait up to about 1 s before it is safe on disk.
- **Mechanism E.** Running each sensor in its own process costs about 1.5 MB more memory than one combined process. In exchange, a crash or hang in the light sensor did not stop the climate sensor, while in one process it stopped both.

To recompute the numbers and figures from the raw logs and benchmark results:

```
python3 docs/evaluation-data/verify_eval.py
python3 bench/analyze.py
```

## Folders

| Folder | What is in it |
|---|---|
| `src/` | All the C code: hub, supervisor, log, sensor programs and drivers |
| `include/` | `roomtrace_msg.h`, the message format both sides follow |
| `tests/` | Test programs and scripts |
| `tools/` | Report scripts (Python, not part of the running product) |
| `bench/` | Mechanism D and E comparison experiments and their results in `bench/results/` (not built by `make`, not part of the running product) |
| `deploy/` | systemd unit and install script |
| `third_party/cjson/` | The JSON parser the hub uses, with its license |
| `logs/` | Raw, unedited logs from the 64.7-hour soak and the performance test on the Pi |
| `docs/` | Problem, design, evaluation, setup guide, and each partner's prompt log and reflection |
| `docs/evaluation-data/` | Soak report CSVs, the script that rechecks the raw logs, the benchmark summary, and the evaluation figures |
| `transcripts/` | Raw Claude Code transcripts, one folder per partner |

## Build and test commands

| Command | What it does |
|---|---|
| `make` | Builds everything into `build/` |
| `make test` | Builds and runs all tests (no hardware needed) |
| `make asan` | Clean rebuild with AddressSanitizer, then the tests (use `make asan CC=clang` on machines without libasan) |
| `make memcheck` | Clean rebuild, then the tests under valgrind |
| `make clean` | Deletes `build/` |

The code is written in C17 and builds with `-Wall -Wextra -Werror`. The product makes no network calls and contains no AI model. Claude Code was used only during development, to help write and check the code.

## Known limits

- The detector (the rule that uses both sensors) and a way to look at the results are not built yet.
- The scale factor for the light sensor (1.8432 lux per count) comes from the datasheet and has not been compared with a light meter.
- A Pi without a network connection can boot with the wrong time. Readings are still saved in the correct order.
- The soak ran a hub built before log rotation was added, so rotation has been tested only by `make test`, not on the Pi.
- Recovery after a power cut is tested only by simulated torn writes. No real power pull was done.
- Unplugging a sensor has been tested only on the mock I2C bus, not on the real sensors.
