# PROBLEM: RoomTrace

## 1. The user

We did not design RoomTrace around one specific person. It is meant for
anyone responsible for a room whose conditions matter and who can't watch
it all the time: someone who needs to know what the room was like
overnight, over a weekend, or while they were away, and needs to trust
that record. Naming one real user would have let us set sharper targets
(which conditions matter, and how fast they need to know). We list that as
a limitation.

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
and what else changed with it. Each sensor runs as its own process, so one
can fail without stopping the other. A rule that analyzes both sensors
together was planned but not implemented (see Future work).

## 5. The mechanisms

- **D, a custom storage layer:** an append-only log with a sequence number
  and CRC32 on every record, so the room's history survives a power cut
  mid-write and recovery can prove what was kept.
- **E, a multi-process architecture:** each sensor in its own process,
  a hub collecting over a Unix domain socket, and a supervisor that
  restarts any process that crashes or goes silent, so one failure doesn't
  stop the whole monitor without a trace.

## 6. The risk

The real hardware. Most of the pipeline was developed on a lab machine
with simulated sensors, and I2C faults, real sensor timing and a real
power cut on the Pi's SD card could behave differently from the
simulation. Leen reports that both sensors are integrated and working
independently on the Pi, and that fault recovery was verified; the
results are in EVALUATION.md.

## Future work

- **Combined sensor analysis:** a rule that uses both sensors together
  (for example, flagging a temperature or humidity change together with a
  change in light). Planned but not implemented; RoomTrace currently
  records and protects the data but does not interpret it.
- **A command-line interface** for querying the log. Not implemented;
  `rtlogcat` and `tools/soak_report.py` read the logs today.
- **A specific user,** to set concrete thresholds and alert targets.
