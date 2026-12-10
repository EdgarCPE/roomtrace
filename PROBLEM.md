# PROBLEM: RoomTrace

## 1. The user

Anyone responsible for a room whose conditions matter and who can't
watch it all the time: the person who needs to know what the room was
like overnight, over a weekend, or while they were away, and needs to
trust that record.

## 2. The problem

Room conditions change when nobody is looking. Temperature, humidity,
pressure and light drift, spike or fail, and by the time someone notices,
the moment has passed and there is no record of when it started or how
long it lasted. A monitor that only shows the current value can't answer
that, and a monitor that quietly crashes, or loses its data in a power
cut, is worse, because its gaps look like calm.

**Goals:**
- Record temperature, humidity, pressure and light continuously, all on
  one clock.
- Keep the data safe: a crash or power cut must not damage or silently
  drop readings already stored.
- Recover on its own: if any part crashes or hangs, it comes back without
  help, and the log says what happened and what was missed.

## 3. Why a device

The room has to be measured from inside it, around the clock, including
at 3 a.m. when nobody is checking. A phone can't do that: it has no
reliable temperature or humidity sensor for the room around it, it
leaves the room with its owner, and its apps get suspended in the
background. A small always-on Raspberry Pi with its own sensors stays in
the room, keeps logging when no one is looking, and restarts itself after
a failure.

## 4. The sensors

- **BME280:** temperature, humidity and barometric pressure, sampled every
  10 s.
- **VEML7700:** ambient light, sampled every second.

Both feed one pipeline, timestamped on one clock and stored in one log, so
any moment in the room's history shows temperature, humidity, pressure and
light together. That is what lets the record show when something changed
and what else changed with it. The analysis rule that uses both sensors
is not built yet.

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
