# PROBLEM: RoomTrace

<!-- TODO (Edgar and Leen): sections 1-3 must come from our M1 memo as
revised. That text is not in the repository, so it has not been filled in
here, to avoid inventing a user or a problem. Paste it in before
submitting and delete this note. -->

## 1. The user

TODO: from the revised M1 memo (a named or nameable person or place).

## 2. The problem

TODO: from the revised M1 memo (what goes wrong, how often, what it costs).

## 3. Why a device

TODO: from the revised M1 memo (the 3 a.m. test, and why a phone app
doesn't already solve it).

## 4. The sensors

- **BME280:** temperature, humidity and barometric pressure, sampled every
  10 s.
- **VEML7700:** ambient light, sampled every second.

Both feed one pipeline, timestamped on one clock and stored in one log, so
any moment in the room's history shows temperature, humidity, pressure and
light together. The analysis rule that uses both sensors is not built yet.

## 5. The mechanisms

- **D, a custom storage layer:** an append-only log with a sequence number
  and CRC32 on every record, so the room's history survives a power cut
  mid-write and recovery can prove what was kept.
- **E, a multi-process architecture:** each sensor in its own process,
  a hub collecting over a Unix domain socket, and a supervisor that
  restarts any process that crashes or goes silent, so one failure doesn't
  stop the whole monitor without a trace.

## 6. The risk

The real hardware. Everything so far has been tested on a lab machine with
simulated sensors. I2C faults, real sensor timing, and a real power cut on
the Pi's SD card are still untested. If the sensors or the SD card behave
differently from our simulation, the failure handling and the crash
recovery have to be shown again on the Pi, before the 48-hour soak.
