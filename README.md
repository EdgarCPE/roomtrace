# RoomTrace

CS 370 term project (Colorado State). RoomTrace is a Raspberry Pi 4 that sits in a room and records light and temperature all day. It answers one question for my roommate: did the afternoon sun heat up her side of the room, and how long after the sun came in?

Two people built it. Leen wrote the two sensor programs. Edgar wrote the hub, the log and the supervisor.

## How it works

Four programs run on the Pi.

- `veml7700` reads the light sensor once a second.
- `bme280` reads temperature, humidity and pressure every 10 seconds.
- `hub` gets their messages on a Unix socket, checks them and writes them to a log.
- `supervisor` starts the other three and restarts any that die or hang. systemd starts the supervisor.

The design is in `docs/DESIGN.md` and the problem it solves is in `docs/PROBLEM.md`. The message format is in `include/roomtrace_msg.h`.

## What you need

- Raspberry Pi 4 with a power supply and a microSD card (16 GB or more)
- SparkFun VEML7700 light sensor (Qwiic), I2C address 0x10
- Adafruit BME280 (product 2652), I2C address 0x77, or 0x76 on some boards
- Two cables with a small plug on one end and four female sockets on the other
- A laptop on the same network

We did not solder. The BME280 comes with loose header pins, and we press them into the holes. That works for a test, but the contact can be poor. If the BME280 comes and goes, a board with a Qwiic port is better.

## Set up from scratch

The long version with pictures of each step is `docs/RoomTrace-Hardware-Setup-Guide.pdf`. This is the short version.

**1. Put the system on the card.** Use Raspberry Pi Imager. Choose Raspberry Pi OS Lite (64-bit). In the settings, set a hostname, a user and password, Wi-Fi, your time zone, and turn on SSH.

**2. Wire it with the power off.** Both sensors share the same four wires. The Pi goes to the light sensor, and the light sensor goes on to the BME280.

| Wire | Signal | Pi pin | BME280 pin |
|---|---|---|---|
| Red | 3.3 V | 1 | VIN |
| Blue | SDA | 3 | SDI |
| Yellow | SCL | 5 | SCK |
| Black | GND | 6 | GND |

Use 3.3 V only. Never connect to a 5 V pin. Check the pins against pinout.xyz before you push anything on.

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

**5. Check the clock.** `timedatectl` must say the system clock is synchronized. Every reading has a timestamp. The Pi has no clock module, so it needs the network.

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

The build treats warnings as errors, so it must print none. `make test` takes a few minutes and needs no sensors. The install script copies the programs to `/opt/roomtrace/bin`, makes a `roomtrace` user, installs the service and starts it. It also starts after a reboot.

## Check that it runs

```
systemctl status roomtrace
sudo tail -f /var/lib/roomtrace/roomtrace.log
journalctl -u roomtrace -f
```

The first should say `active (running)`. The log shows each reading, one light line a second and three climate lines every 10 seconds. The journal shows events only: errors, restarts, rejected messages.

Each log line looks like `RT1 <crc32> <seq> <length> <json>`. The log rotates at 16 MiB and keeps 30 old files.

## Try a failure

Pull the cable between the light sensor and the BME280 for a minute. The journal shows `SENSOR_ERR`, then `DEGRADED` after about 30 seconds. Plug it back in and you get `RECOVERED`. To kill a program on purpose:

```
sudo pkill -9 -x bme280
```

The supervisor restarts it and both logs say so.

## The 48-hour run

Restart the service, write down the time, and leave it alone for 48 hours. Afterwards, copy the logs and run the report. The steps are in `deploy/README.md`.

```
python3 tools/soak_report.py ~/soak-logs --csv ~/soak-csv > ~/soak-report.txt
```

## Folders

| Folder | What is in it |
|---|---|
| `src/` | All the C code: hub, supervisor, log, sensor programs and drivers |
| `include/` | `roomtrace_msg.h`, the message format both sides follow |
| `tests/` | Test programs and scripts |
| `tools/` | Report scripts (Python, not part of the running product) |
| `deploy/` | systemd unit and install script |
| `third_party/cjson/` | The JSON parser the hub uses, with its license |
| `docs/` | Problem, design, setup guide, and each partner's prompt log and reflection |
| `transcripts/` | Raw Claude Code transcripts, one folder per partner |

## Build and test commands

| Command | What it does |
|---|---|
| `make` | Builds everything into `build/` |
| `make test` | Builds and runs all tests (no hardware needed) |
| `make asan` | Clean rebuild with AddressSanitizer, then the tests |
| `make memcheck` | Clean rebuild, then the tests under valgrind |
| `make clean` | Deletes `build/` |

The code is C17 and builds with `-Wall -Wextra -Werror`. The product makes no network calls and uses no AI model. Claude Code was used only to help write and check the code.

## Known limits

- The detector (the rule that uses both sensors) and a way to look at the results are not built yet.
- The scale factor for the light sensor (1.8432 lux per count) comes from the datasheet and has not been compared with a light meter.
- A Pi without network can boot with the wrong time. Readings are still saved in the right order.
