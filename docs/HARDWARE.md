# RoomTrace Hardware List

## Core components

| # | Component | Purpose | Interface | I2C address |
|---|---|---|---|---|
| 1 | Raspberry Pi 4 Model B, 4 GB | Runs every RoomTrace process: the two sensor programs, the hub and the supervisor | — | — |
| 2 | SparkFun VEML7700 light sensor (Qwiic) | Light level on Ghala's side, one reading per second | I2C | 0x10 |
| 3 | Adafruit BME280 (product 2652) | Temperature, humidity and pressure, one reading every 10 seconds | I2C | 0x77 by default, or 0x76 if SDO is wired to GND. The software tries both. |

## Supporting parts

| # | Part | Notes |
|---|---|---|
| 4 | microSD card, 16 GB or more | Holds Raspberry Pi OS and the logs (about 22 MB per day, at most about 500 MB) |
| 5 | Official USB-C power supply | A weak supply can cause reboots during the 48-hour run |
| 6 | Two Qwiic cables with four female sockets (Adafruit 4397) | One connects the Pi to the VEML7700, the other connects the VEML7700 to the BME280 |
| 7 | Enclosure | Optional |

## Wiring

Both sensors share one I2C bus.

| Signal | Pi 4 pin |
|---|---|
| 3.3 V | pin 1 |
| SDA | pin 3 (GPIO 2) |
| SCL | pin 5 (GPIO 3) |
| GND | pin 6 |

The sensors must be powered from 3.3 V only, never from 5 V. The I2C wires should be as short as the sensor placement allows, because long wires make the bus less reliable. The BME280 header pins are pressed in without solder, so their contact should be checked if the sensor drops out.

## Checking the setup

With everything connected, run:

```
i2cdetect -y 1
```

The output should show 0x10 (VEML7700) and 0x77 or 0x76 (BME280). The BME280 chip ID, read with `i2cget -y 1 0x77 0xD0`, should be 0x60. A board that returns 0x58 is a BMP280, which has no humidity sensor.

The setup has no real-time clock module, so the Pi takes its time from the network.
