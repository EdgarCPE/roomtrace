# RoomTrace hardware list

## Core components

| # | Component | Purpose | Interface | I2C address |
|---|---|---|---|---|
| 1 | Raspberry Pi 4 | Runs every RoomTrace process: sensors, hub and supervisor | — | — |
| 2 | VEML7700 ambient light sensor breakout | Light level on Ghala's side, 1 reading per second | I2C | 0x10 |
| 3 | BME280 breakout | Temperature, humidity and pressure, every 10 seconds | I2C | 0x77 (Adafruit 2652 default), 0x76 if SDO is wired to GND; the software tries both |

## Supporting parts

| # | Part | Notes |
|---|---|---|
| 5 | microSD card, 16 GB or more | Raspberry Pi OS and the logs (about 22 MB per day, at most 500 MB) |
| 6 | Official Pi 4 USB-C power supply, 5 V 3 A | A weak supply can cause reboots during the 48-hour soak |
| 7 | Jumper wires (female-female) or a breadboard | Shared I2C bus: 3.3 V, GND, SDA, SCL |
| 8 | Longer wire for the light sensor (0.5 to 1 m) | The VEML7700 sits in the sun patch; the BME280 stays shaded |
| 9 | Enclosure (case or food container) | Optional |

## Wiring

Both sensors share one bus:

| Signal | Pi 4 pin |
|---|---|
| 3.3 V | pin 1 |
| SDA | pin 3 (GPIO 2) |
| SCL | pin 5 (GPIO 3) |
| GND | pin 6 |

- Power the sensors from 3.3 V only, never 5 V.
- Keep the I2C wires as short as the sensor placement allows; long runs make the bus unreliable.
- Check the BME280's chip ID reads 0x60. A board that reads 0x58 is a BMP280, which has no humidity sensor.

## Checking the setup

With everything connected, run:

```
i2cdetect -y 1
```

It should show 0x10 (VEML7700) and 0x76 or 0x77 (BME280).

We have no real-time clock module, so the Pi takes its time from the network.
